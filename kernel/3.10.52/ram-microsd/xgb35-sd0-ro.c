/* GPL-2.0. XGB35 removable SD0, RW/4-bit/HS RAM bring-up with zero-copy multi-SG local DMA and GIC IRQ.
 * The controller has a local DMA address and counter at 0x34 and 0x38
 * (ATS3605 BootROM 0xffff2778). The S500 DMA interface is different.
 */
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/mmc/host.h>
#include <linux/mmc/mmc.h>
#include <linux/mmc/sd.h>
#include <linux/io.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/delay.h>
#include <linux/scatterlist.h>
#include <linux/spinlock.h>
#include <linux/timer.h>
#include <linux/wait.h>
#include <linux/workqueue.h>
#include <linux/err.h>

#define ENABLE 0x00
#define CTL 0x04
#define STATE 0x08
#define CMD 0x0c
#define ARG 0x10
#define RSP 0x14
#define BLKSZ 0x2c
#define BLOCKS 0x30
#define DMA_ADDR 0x34
#define DMA_COUNT 0x38

#define CTL_START BIT(7)
#define CTL_LBE BIT(6)
#define CTL_TOUT (0xe4000000U)
#define STATE_CRC7 BIT(0)
#define STATE_RD_CRC BIT(1)
#define STATE_WR_CRC BIT(2)
#define STATE_CMD_TO BIT(4)
#define STATE_TEI BIT(5)
#define STATE_TEIE BIT(6)
#define STATE_CLR_SAFE BIT(9)
#define STATE_DATA_TO BIT(15)
#define DMA_IRQ_EN BIT(28)
#define DMA_IRQ_PD BIT(29)
#define DMA_START BIT(31)

#define FALLBACK_SIZE 4096
#define MAX_REQ_BYTES (512 * 1024)

#define SD_GATE BIT(5)
#define SD_RESET BIT(4)
#define MFP_MASK 0xff9e0 /* MFP2 bits 19:11 and 8:5 */

/* These peripherals have a static device mapping in xgb35_map_io(). */
static void __iomem *const cmu = (void __iomem *)0xf8150000;
static void __iomem *const gpio = (void __iomem *)0xf81c0000;
static void __iomem *const sd = (void __iomem *)0xf8340000;
static struct platform_device *pdev;
static struct mmc_host *host;
static void *fallback_buf;
static dma_addr_t fallback_addr;
static u32 old_gate, old_reset, old_clk, old_mux, old_drv, old_pull, old_pad;
static u8 rd_delay = 15, wr_delay;
static u32 sd_delays = 15U << 16;
static unsigned int bus_width;
static unsigned int last_ios_clock;
static unsigned long last_logged_clk;
static unsigned int last_logged_width = 99;
static u32 cur_div;
static u32 min_div_floor = 2;
static unsigned int err_streak;
static int sd_irq = -1;
static DEFINE_SPINLOCK(sd_lock);
static struct scatterlist *cur_sg;
static int sg_rem;
static struct mmc_request *active_mrq;
static bool active_unmap_local;
static struct mmc_request *done_mrq;
static u32 done_state;
static bool done_timed_out;
static bool done_unmap_local;
static struct timer_list sd_timer;
static struct work_struct sd_done_work;
static DECLARE_WAIT_QUEUE_HEAD(wq);
static bool powered;
static bool readonly;
module_param(readonly, bool, 0444);
MODULE_PARM_DESC(readonly, "Expose SD0 block device read-only (default false)");
static unsigned int max_mhz = 90;
module_param(max_mhz, uint, 0444);
MODULE_PARM_DESC(max_mhz, "Maximum SD0 High-Speed bus clock in MHz (default 90; CMU=2x)");
static bool use_cmd23 = true;
module_param(use_cmd23, bool, 0444);
MODULE_PARM_DESC(use_cmd23, "Enable MMC_CAP_CMD23 pre-defined block count (default true)");

static void update(void __iomem *reg, u32 mask, u32 value)
{
	writel((readl(reg) & ~mask) | (value & mask), reg);
}

static void refresh_delays(void)
{
	sd_delays = ((u32)(wr_delay & 15) << 20) | ((u32)(rd_delay & 15) << 16);
}

static void reset_controller(void)
{
	update(cmu + 0xa8, SD_RESET, 0);
	udelay(2);
	update(cmu + 0xa8, SD_RESET, SD_RESET);
	udelay(2);
}

static void program_enable(void)
{
	writel(BIT(10) | BIT(7) | BIT(6) | bus_width, sd + ENABLE);
	if (sd_irq > 0) {
		u32 st = readl(sd + STATE) & ~(STATE_CLR_SAFE | STATE_TEI);
		writel(st | STATE_TEIE, sd + STATE);
	}
}

static bool kick_next_sg_locked(void)
{
	u32 len;

	if (sg_rem <= 0 || !cur_sg)
		return false;
	len = sg_dma_len(cur_sg);
	writel(sg_dma_address(cur_sg), sd + DMA_ADDR);
	writel(len | (sd_irq > 0 ? DMA_IRQ_EN : 0), sd + DMA_COUNT);
	writel(len | DMA_START | (sd_irq > 0 ? DMA_IRQ_EN : 0), sd + DMA_COUNT);
	cur_sg = sg_next(cur_sg);
	sg_rem--;
	return true;
}

static void maybe_downclock(const char *reason, unsigned int weight);
static void sd_done_work_fn(struct work_struct *w);
static void sd_timeout_fn(unsigned long arg);

static enum dma_data_direction sd_data_dir(const struct mmc_data *data)
{
	return (data->flags & MMC_DATA_WRITE) ? DMA_TO_DEVICE : DMA_FROM_DEVICE;
}

static void finish_cmd_status(struct mmc_command *cmd, struct mmc_data *data, u32 state)
{
	u32 flags = mmc_resp_type(cmd);
	int i;

	if ((flags & MMC_RSP_PRESENT) && (state & STATE_CMD_TO))
		cmd->error = -ETIMEDOUT;
	else if ((flags & MMC_RSP_CRC) && (state & STATE_CRC7)) {
		cmd->error = -EILSEQ;
		maybe_downclock("cmd crc7", 1);
	} else if (flags & MMC_RSP_136) {
		for (i = 0; i < 4; i++)
			cmd->resp[3 - i] = readl(sd + RSP + 4 * i);
	} else if (flags & MMC_RSP_PRESENT) {
		cmd->resp[0] = (readl(sd + RSP) >> 8) | (readl(sd + RSP + 4) << 24);
	}

	if (data && !cmd->error) {
		u32 total = data->blksz * data->blocks;

		if (state & STATE_DATA_TO) {
			data->error = -ETIMEDOUT;
			maybe_downclock("data timeout", 2);
		} else if ((data->flags & MMC_DATA_READ) && (state & STATE_RD_CRC)) {
			rd_delay = rd_delay ? rd_delay - 1 : 15;
			refresh_delays();
			data->error = -EILSEQ;
			maybe_downclock("read crc", 1);
		} else if ((data->flags & MMC_DATA_WRITE) && (state & STATE_WR_CRC)) {
			wr_delay = wr_delay ? wr_delay - 1 : 15;
			refresh_delays();
			data->error = -EILSEQ;
			maybe_downclock("write crc", 1);
		} else {
			data->bytes_xfered = total;
			err_streak = 0;
		}
	}

	if ((cmd->error && cmd->error != -ETIMEDOUT) || (data && (cmd->error || data->error)))
		pr_warn_ratelimited("xgb35-sd0 CMD%u err=%d data_err=%d state=%08x blks=%u flags=%x wr=%u rd=%u\n",
				    cmd->opcode, cmd->error, data ? data->error : 0, state,
				    data ? data->blocks : 0, data ? data->flags : 0, wr_delay, rd_delay);
}

static irqreturn_t sd0_irq_handler(int irq, void *dev_id)
{
	unsigned long flags;
	u32 st, dma, err_st;
	bool ours = false, wake = false, sched_work = false, unmap_local;
	struct mmc_request *mrq, *fast_mrq = NULL;

	spin_lock_irqsave(&sd_lock, flags);
	st = readl(sd + STATE);
	dma = readl(sd + DMA_COUNT);

	if (dma & DMA_IRQ_PD) {
		writel(dma | DMA_IRQ_PD, sd + DMA_COUNT);
		ours = true;
		if (!kick_next_sg_locked() && !active_mrq)
			wake = true;
	}
	if (st & STATE_TEI) {
		writel((st & ~STATE_CLR_SAFE) | STATE_TEI, sd + STATE);
		ours = true;
		if (!active_mrq)
			wake = true;
	}
	if (active_mrq && !(readl(sd + CTL) & CTL_START) &&
	    sg_rem == 0 && !(readl(sd + DMA_COUNT) & DMA_START)) {
		del_timer(&sd_timer);
		mrq = active_mrq;
		unmap_local = active_unmap_local;
		active_mrq = NULL;
		active_unmap_local = false;
		err_st = st | readl(sd + STATE);
		if (!unmap_local && mrq->sbc &&
		    !(err_st & (STATE_CMD_TO | STATE_CRC7 | STATE_DATA_TO |
				STATE_RD_CRC | STATE_WR_CRC))) {
			u32 flags_r = mmc_resp_type(mrq->cmd);

			if (flags_r & MMC_RSP_PRESENT)
				mrq->cmd->resp[0] = (readl(sd + RSP) >> 8) |
						    (readl(sd + RSP + 4) << 24);
			mrq->data->bytes_xfered = mrq->data->blksz * mrq->data->blocks;
			err_streak = 0;
			fast_mrq = mrq;
		} else {
			done_mrq = mrq;
			done_state = err_st;
			done_timed_out = false;
			done_unmap_local = unmap_local;
			sched_work = true;
		}
	}
	spin_unlock_irqrestore(&sd_lock, flags);

	if (fast_mrq)
		mmc_request_done(host, fast_mrq);
	else if (sched_work)
		schedule_work(&sd_done_work);
	else if (wake)
		wake_up(&wq);
	return ours ? IRQ_HANDLED : IRQ_NONE;
}

static void sd_timeout_fn(unsigned long arg)
{
	unsigned long flags;
	bool sched_work = false;

	spin_lock_irqsave(&sd_lock, flags);
	if (active_mrq) {
		done_mrq = active_mrq;
		done_unmap_local = active_unmap_local;
		active_mrq = NULL;
		active_unmap_local = false;
		cur_sg = NULL;
		sg_rem = 0;
		done_timed_out = true;
		sched_work = true;
	}
	spin_unlock_irqrestore(&sd_lock, flags);

	if (sched_work)
		schedule_work(&sd_done_work);
}

static bool transfer_done(bool has_data)
{
	unsigned long flags;
	bool done;

	spin_lock_irqsave(&sd_lock, flags);
	done = !(readl(sd + CTL) & CTL_START);
	if (done && has_data) {
		if (sd_irq <= 0 && !(readl(sd + DMA_COUNT) & DMA_START) &&
		    kick_next_sg_locked())
			done = false;
		else
			done = (sg_rem == 0) && !(readl(sd + DMA_COUNT) & DMA_START);
	}
	spin_unlock_irqrestore(&sd_lock, flags);
	return done;
}

static bool wait_transfer(bool has_data)
{
	if (sd_irq > 0)
		return wait_event_timeout(wq, transfer_done(has_data),
					  msecs_to_jiffies(2000)) > 0;

	{
		unsigned long end = jiffies + msecs_to_jiffies(2000);
		while (!transfer_done(has_data)) {
			if (time_after_eq(jiffies, end))
				return false;
			usleep_range(20, 50);
		}
		return true;
	}
}

static bool poll_ctl_idle(void)
{
	unsigned long end = jiffies + msecs_to_jiffies(300);
	while (readl(sd + CTL) & CTL_START) {
		if (time_after_eq(jiffies, end))
			return false;
		usleep_range(20, 50);
	}
	return true;
}

static int get_ro(struct mmc_host *mmc)
{
	return readonly ? 1 : 0;
}

static bool write_cmd_blocked(const struct mmc_command *cmd, const struct mmc_data *data)
{
	if (!readonly)
		return false;
	if (data && (data->flags & MMC_DATA_WRITE))
		return true;
	switch (cmd->opcode) {
	case 24: case 25: case 27: case 28: case 29:
	case 32: case 33: case 38: case 42:
		return true;
	default:
		return false;
	}
}

static bool sg_is_aligned(struct mmc_data *data)
{
	struct scatterlist *sg;
	int i;

	for_each_sg(data->sg, sg, data->sg_len, i) {
		if ((sg->offset & 3) || (sg->length & 3))
			return false;
	}
	return true;
}

static unsigned long sd_dev_pll_hz(void)
{
	unsigned long hz = 6000000UL * (readl(cmu + 4) & 0x7f);
	return hz ? hz : 600000000UL;
}

static void apply_delays_for_hz(unsigned long actual)
{
	if (actual > 52000000UL) {
		wr_delay = 10;
		rd_delay = 8;
	} else if (actual > 26000000UL) {
		wr_delay = 8;
		rd_delay = 9;
	} else {
		wr_delay = 10;
		rd_delay = 10;
	}
	refresh_delays();
}

static void maybe_downclock(const char *reason, unsigned int weight)
{
	unsigned long dev_pll, actual;

	if (last_ios_clock <= 400000 || cur_div < 2U || cur_div >= 13U)
		return;
	err_streak += weight;
	if (err_streak < 4U)
		return;
	err_streak = 0;
	cur_div++;
	if (cur_div > min_div_floor)
		min_div_floor = cur_div;
	writel(cur_div, cmu + 0x50);
	dev_pll = sd_dev_pll_hz();
	actual = (dev_pll / 2) / (cur_div + 1U);
	apply_delays_for_hz(actual);
	last_logged_clk = actual;
	pr_warn("xgb35-sd0: %s, downclocking to div=%u sd=%lu Hz (cmu=%lu Hz wr=%u rd=%u)\n",
		reason, cur_div, actual, actual * 2, wr_delay, rd_delay);
}

static void start_data_cmd_locked(struct mmc_command *cmd, struct mmc_data *data,
				  dma_addr_t first_addr, u32 first_len, int nents,
				  bool use_sg_dma, struct mmc_request *mrq,
				  bool unmap_local)
{
	u32 mode = (data->flags & MMC_DATA_WRITE) ? 5 : 4;
	u32 irq_en = sd_irq > 0 ? DMA_IRQ_EN : 0;

	if (mrq) {
		active_mrq = mrq;
		active_unmap_local = unmap_local;
	}
	if (use_sg_dma && nents > 1) {
		cur_sg = sg_next(data->sg);
		sg_rem = nents - 1;
	} else {
		cur_sg = NULL;
		sg_rem = 0;
	}
	writel(data->blksz, sd + BLKSZ);
	writel(data->blocks, sd + BLOCKS);
	writel(first_addr, sd + DMA_ADDR);
	writel(first_len | irq_en, sd + DMA_COUNT);
	writel(cmd->opcode, sd + CMD);
	writel(cmd->arg, sd + ARG);
	writel(CTL_TOUT | CTL_LBE | sd_delays | CTL_START | mode, sd + CTL);
	writel(first_len | DMA_START | irq_en, sd + DMA_COUNT);
	if (mrq)
		mod_timer(&sd_timer, jiffies + msecs_to_jiffies(2000));
}

static int exec_cmd(struct mmc_command *cmd, struct mmc_data *data)
{
	u32 mode, state, flags = mmc_resp_type(cmd), total = 0, first_len = 0;
	dma_addr_t first_addr = 0;
	enum dma_data_direction dir = DMA_NONE;
	bool use_sg_dma = false;
	unsigned long irqflags;
	int nents = 0;

	if (write_cmd_blocked(cmd, data)) {
		cmd->error = -EROFS;
		return -EROFS;
	}
	if (data) {
		total = data->blksz * data->blocks;
		if (!total || total > MAX_REQ_BYTES || !data->blksz || data->blksz > 512) {
			cmd->error = -EINVAL;
			return -EINVAL;
		}
		dir = sd_data_dir(data);
		if (sg_is_aligned(data)) {
			nents = dma_map_sg(&pdev->dev, data->sg, data->sg_len, dir);
			if (nents <= 0) {
				data->error = -ENOMEM;
				return -ENOMEM;
			}
			use_sg_dma = true;
			first_addr = sg_dma_address(data->sg);
			first_len = sg_dma_len(data->sg);
		} else {
			if (total > FALLBACK_SIZE) {
				data->error = -EINVAL;
				return -EINVAL;
			}
			if ((data->flags & MMC_DATA_WRITE) &&
			    sg_copy_to_buffer(data->sg, data->sg_len, fallback_buf, total) != total) {
				data->error = -EIO;
				return -EIO;
			}
			wmb();
			first_addr = fallback_addr;
			first_len = total;
		}
	}
	if (!cmd->opcode) {
		/* Initial 8-clock train before GO_IDLE_STATE. */
		writel(sd_delays | (8 << 8) | CTL_START | 8, sd + CTL);
		if (!poll_ctl_idle())
			goto timeout;
	}
	if (data) {
		spin_lock_irqsave(&sd_lock, irqflags);
		start_data_cmd_locked(cmd, data, first_addr, first_len, nents,
				      use_sg_dma, NULL, false);
		spin_unlock_irqrestore(&sd_lock, irqflags);
	} else {
		mode = !(flags & MMC_RSP_PRESENT) ? 0 :
		       (flags & MMC_RSP_136) ? 2 : (flags & MMC_RSP_BUSY) ? 3 : 1;
		writel(cmd->opcode, sd + CMD);
		writel(cmd->arg, sd + ARG);
		writel(sd_delays | CTL_START | mode, sd + CTL);
	}
	if (!wait_transfer(!!data))
		goto timeout;
	state = readl(sd + STATE);
	finish_cmd_status(cmd, data, state);
	if (data && !cmd->error && !data->error && (data->flags & MMC_DATA_READ) && !use_sg_dma) {
		rmb();
		if (sg_copy_from_buffer(data->sg, data->sg_len, fallback_buf, total) != total) {
			data->error = -EIO;
			data->bytes_xfered = 0;
		}
	}
	if (use_sg_dma)
		dma_unmap_sg(&pdev->dev, data->sg, data->sg_len, dir);
	return cmd->error ? cmd->error : (data ? data->error : 0);

timeout:
	spin_lock_irqsave(&sd_lock, irqflags);
	cur_sg = NULL;
	sg_rem = 0;
	spin_unlock_irqrestore(&sd_lock, irqflags);
	pr_warn_ratelimited("xgb35-sd0 CMD%u timeout state=%08x ctl=%08x dma=%08x\n",
			    cmd->opcode, readl(sd + STATE), readl(sd + CTL), readl(sd + DMA_COUNT));
	reset_controller();
	program_enable();
	if (data)
		maybe_downclock("xfer timeout", 2);
	if (use_sg_dma)
		dma_unmap_sg(&pdev->dev, data->sg, data->sg_len, dir);
	cmd->error = -ETIMEDOUT;
	return -ETIMEDOUT;
}

static void sd_done_work_fn(struct work_struct *w)
{
	struct mmc_request *mrq = done_mrq;
	u32 st = done_state;
	bool timed_out = done_timed_out;
	bool unmap_local = done_unmap_local;

	done_mrq = NULL;
	if (!mrq)
		return;
	if (timed_out) {
		pr_warn_ratelimited("xgb35-sd0 CMD%u timeout state=%08x ctl=%08x dma=%08x\n",
				    mrq->cmd->opcode, readl(sd + STATE),
				    readl(sd + CTL), readl(sd + DMA_COUNT));
		reset_controller();
		program_enable();
		maybe_downclock("xfer timeout", 2);
		mrq->cmd->error = -ETIMEDOUT;
	} else {
		finish_cmd_status(mrq->cmd, mrq->data, st);
	}
	if (unmap_local && mrq->data)
		dma_unmap_sg(&pdev->dev, mrq->data->sg, mrq->data->sg_len,
			     sd_data_dir(mrq->data));
	if (mrq->stop && (!mrq->sbc || mrq->cmd->error || (mrq->data && mrq->data->error)))
		exec_cmd(mrq->stop, NULL);
	mmc_request_done(host, mrq);
}

static void pre_req(struct mmc_host *mmc, struct mmc_request *mrq, bool is_first_req)
{
	struct mmc_data *data = mrq->data;
	u32 total;
	int nents;

	if (!data)
		return;
	data->host_cookie = 0;
	total = data->blksz * data->blocks;
	if (sd_irq <= 0 || write_cmd_blocked(mrq->cmd, data) || !total ||
	    total > MAX_REQ_BYTES || !data->blksz || data->blksz > 512 ||
	    !sg_is_aligned(data))
		return;
	nents = dma_map_sg(&pdev->dev, data->sg, data->sg_len, sd_data_dir(data));
	if (nents > 0)
		data->host_cookie = nents;
}

static void post_req(struct mmc_host *mmc, struct mmc_request *mrq, int err)
{
	struct mmc_data *data = mrq->data;

	if (data && data->host_cookie > 0) {
		dma_unmap_sg(&pdev->dev, data->sg, data->sg_len, sd_data_dir(data));
		data->host_cookie = 0;
	}
}

static void request(struct mmc_host *mmc, struct mmc_request *mrq)
{
	struct mmc_data *data = mrq->data;
	u32 total;

	if (mrq->sbc) {
		exec_cmd(mrq->sbc, NULL);
		if (mrq->sbc->error) {
			mmc_request_done(mmc, mrq);
			return;
		}
	}
	total = data ? (data->blksz * data->blocks) : 0;
	if (sd_irq > 0 && data && !write_cmd_blocked(mrq->cmd, data) &&
	    total > 0 && total <= MAX_REQ_BYTES && data->blksz > 0 &&
	    data->blksz <= 512 && sg_is_aligned(data)) {
		bool unmap_local = false;
		int nents = data->host_cookie;
		unsigned long irqflags;

		if (nents <= 0) {
			nents = dma_map_sg(&pdev->dev, data->sg, data->sg_len,
					   sd_data_dir(data));
			if (nents <= 0) {
				data->error = -ENOMEM;
				mmc_request_done(mmc, mrq);
				return;
			}
			unmap_local = true;
		}
		spin_lock_irqsave(&sd_lock, irqflags);
		start_data_cmd_locked(mrq->cmd, data, sg_dma_address(data->sg),
				      sg_dma_len(data->sg), nents, true,
				      mrq, unmap_local);
		spin_unlock_irqrestore(&sd_lock, irqflags);
		return;
	}
	exec_cmd(mrq->cmd, data);
	if (mrq->stop && (!mrq->sbc || mrq->cmd->error || (data && data->error)))
		exec_cmd(mrq->stop, NULL);
	mmc_request_done(mmc, mrq);
}

static void set_ios(struct mmc_host *mmc, struct mmc_ios *ios)
{
	unsigned long dev_pll;
	u32 div;

	if (ios->power_mode == MMC_POWER_OFF) {
		writel(0, sd + ENABLE);
		powered = false;
		last_ios_clock = 0;
		last_logged_clk = 0;
		last_logged_width = 99;
		cur_div = 0;
		min_div_floor = 2U;
		err_streak = 0;
		return;
	}
	if (!powered) {
		reset_controller();
		powered = true;
	}
	bus_width = (ios->bus_width == MMC_BUS_WIDTH_4) ? 1 : 0;
	dev_pll = sd_dev_pll_hz();
	if (!ios->clock || ios->clock <= 400000) {
		u32 slow = clamp_t(u32, DIV_ROUND_UP(dev_pll / 256, 400000UL) - 1U, 0U, 25U);

		cur_div = 0;
		err_streak = 0;
		writel(0x100U | slow, cmu + 0x50);
		if (ios->clock != last_ios_clock) {
			wr_delay = 0;
			rd_delay = 15;
			refresh_delays();
			last_ios_clock = ios->clock;
		}
	} else {
		unsigned long target = ios->clock;
		unsigned long actual;

		if (target >= 50000000UL && host->f_max > target)
			target = host->f_max;
		div = clamp_t(u32, DIV_ROUND_UP(dev_pll / 2, target) - 1U, min_div_floor, 25U);
		cur_div = div;
		writel(div, cmu + 0x50);
		actual = (dev_pll / 2) / (div + 1U);
		if (ios->clock != last_ios_clock) {
			apply_delays_for_hz(actual);
			last_ios_clock = ios->clock;
		}
		if (actual != last_logged_clk || bus_width != last_logged_width) {
			last_logged_clk = actual;
			last_logged_width = bus_width;
			pr_info("xgb35-sd0: bus=%u-bit sd=%lu Hz (cmu=%lu Hz req=%u target=%lu div=%u wr=%u rd=%u)\n",
				bus_width ? 4 : 1, actual, actual * 2, ios->clock, target, div, wr_delay, rd_delay);
		}
	}
	program_enable();
}

static const struct mmc_host_ops ops = {
	.request = request,
	.pre_req = pre_req,
	.post_req = post_req,
	.set_ios = set_ios,
	.get_ro = get_ro,
};

static int __init init_sd(void)
{
	struct device_node *node;
	struct resource res;
	unsigned int clamped_mhz;
	int ret;

	if (!of_machine_is_compatible("actions,ats3605"))
		return -ENODEV;
	node = of_find_node_by_path("/mmc@b0340000");
	if (!node)
		return -ENODEV;
	ret = of_address_to_resource(node, 0, &res);
	sd_irq = irq_of_parse_and_map(node, 0);
	of_node_put(node);
	if (ret || res.start != 0xb0340000 || resource_size(&res) != 0x100)
		return -ENODEV;
	if (!request_mem_region(res.start, resource_size(&res), "xgb35-sd0-ro"))
		return -EBUSY;
	pdev = platform_device_register_simple("xgb35-sd0-ro", -1, NULL, 0);
	if (IS_ERR(pdev)) {
		ret = PTR_ERR(pdev);
		goto region;
	}
	pdev->dev.coherent_dma_mask = DMA_BIT_MASK(32);
	pdev->dev.dma_mask = &pdev->dev.coherent_dma_mask;
	host = mmc_alloc_host(0, &pdev->dev);
	if (!host) {
		ret = -ENOMEM;
		goto device;
	}
	fallback_buf = dma_alloc_coherent(&pdev->dev, FALLBACK_SIZE, &fallback_addr, GFP_KERNEL);
	if (!fallback_buf) {
		ret = -ENOMEM;
		goto free_host;
	}
	old_gate = readl(cmu + 0xa0);
	old_reset = readl(cmu + 0xa8);
	old_clk = readl(cmu + 0x50);
	old_mux = readl(gpio + 0x48);
	old_drv = readl(gpio + 0x84);
	old_pull = readl(gpio + 0x64);
	old_pad = readl(gpio + 0x74);
	update(gpio + 0x74, BIT(1), BIT(1));
	update(gpio + 0x48, MFP_MASK, 0);
	update(gpio + 0x84, 0xcf0000, 0xcf0000);
	update(gpio + 0x64, 0x3f078, 0x3f078);
	update(cmu + 0xa0, SD_GATE, SD_GATE);
	reset_controller();
	setup_timer(&sd_timer, sd_timeout_fn, 0);
	INIT_WORK(&sd_done_work, sd_done_work_fn);
	if (sd_irq > 0) {
		ret = request_irq(sd_irq, sd0_irq_handler, 0, "xgb35-sd0", pdev);
		if (ret) {
			pr_warn("xgb35-sd0: request_irq(%d) failed (%d), polling\n",
				sd_irq, ret);
			sd_irq = -1;
		}
	}
	cur_div = 0;
	min_div_floor = 2U;
	err_streak = 0;
	clamped_mhz = clamp(max_mhz, 1U, 110U);
	host->ops = &ops;
	host->ocr_avail = MMC_VDD_32_33 | MMC_VDD_33_34;
	host->caps = MMC_CAP_4_BIT_DATA | MMC_CAP_SD_HIGHSPEED | (use_cmd23 ? MMC_CAP_CMD23 : 0);
	host->f_min = 200000;
	host->f_max = clamped_mhz * 1000000U;
	host->max_segs = 128;
	host->max_blk_size = 512;
	host->max_blk_count = MAX_REQ_BYTES / 512;
	host->max_req_size = MAX_REQ_BYTES;
	host->max_seg_size = MAX_REQ_BYTES;
	ret = mmc_add_host(host);
	if (!ret) {
		pr_info("xgb35-sd0: %s 4-bit HS async CMD23 multi-SG (f_max=%u Hz, dev_pll=%lu Hz, old_clk=%#x, irq=%d)\n",
			readonly ? "RO" : "RW", host->f_max, sd_dev_pll_hz(), old_clk, sd_irq);
		return 0;
	}
	del_timer_sync(&sd_timer);
	cancel_work_sync(&sd_done_work);
	if (sd_irq > 0)
		free_irq(sd_irq, pdev);
	update(cmu + 0xa0, SD_GATE, old_gate);
	update(cmu + 0xa8, SD_RESET, old_reset);
	writel(old_clk, cmu + 0x50);
	update(gpio + 0x64, 0x3f078, old_pull);
	update(gpio + 0x84, 0xcf0000, old_drv);
	update(gpio + 0x48, MFP_MASK, old_mux);
	update(gpio + 0x74, BIT(1), old_pad);
	dma_free_coherent(&pdev->dev, FALLBACK_SIZE, fallback_buf, fallback_addr);
free_host:
	mmc_free_host(host);
device:
	platform_device_unregister(pdev);
region:
	release_mem_region(res.start, resource_size(&res));
	return ret;
}

static void __exit exit_sd(void)
{
	mmc_remove_host(host);
	del_timer_sync(&sd_timer);
	cancel_work_sync(&sd_done_work);
	if (sd_irq > 0)
		free_irq(sd_irq, pdev);
	reset_controller();
	update(cmu + 0xa8, SD_RESET, old_reset);
	writel(old_clk, cmu + 0x50);
	update(cmu + 0xa0, SD_GATE, old_gate);
	update(gpio + 0x64, 0x3f078, old_pull);
	update(gpio + 0x84, 0xcf0000, old_drv);
	update(gpio + 0x48, MFP_MASK, old_mux);
	update(gpio + 0x74, BIT(1), old_pad);
	dma_free_coherent(&pdev->dev, FALLBACK_SIZE, fallback_buf, fallback_addr);
	mmc_free_host(host);
	platform_device_unregister(pdev);
	release_mem_region(0xb0340000, 0x100);
}

module_init(init_sd);
module_exit(exit_sd);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("XGB35 removable SD0 host (RW 4-bit HS multi-SG DMA)");
