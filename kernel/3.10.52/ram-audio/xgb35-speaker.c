/* GPL-2.0. ATS3605 I2S0 stereo playback over ATC2603C and shared dmaengine (DRQ 3). */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/dmaengine.h>
#include <linux/i2c.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_gpio.h>
#include <linux/of_i2c.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <sound/core.h>
#include <sound/control.h>
#include <sound/pcm.h>
#include <sound/pcm_params.h>

/* ATC2603C four-wire I2S and analog bias from atc2603c_pa_up_all. */
static const struct { u8 reg; u16 mask, value; } codec_route[] = {
	{ 0xd6, 0x73, 0x73 }, /* PAD_EN: enable the codec pins */
	{ 0xd0, 0x03, 0x00 }, /* MFP_CTL: select four-wire I2S */
	{ 0x51, 0x60, 0x40 }, /* PMU_BDG_CTL: audio bias */
};

struct xgb_audio {
	struct snd_card *card;
	void __iomem *i2s;
	dma_addr_t fifo;
	struct dma_chan *tx_chan;
	dma_cookie_t cookie;
	struct regmap *codec;
	struct device *pmic;
	struct clk *clocks[3]; /* audio_pll, i2srx, i2stx */
	int amp, amp_on;
	spinlock_t lock;
	struct mutex mixer_lock;
	int volume;
	struct snd_pcm_substream *stream;
	u16 old_codec[8], old_cmu;
	u16 old_route[ARRAY_SIZE(codec_route)];
	bool powered;
};

/* ATC2603C DAC_VOLUMECTL0: two 3/8 dB codes, 0xbf is unity. */
static int dac_volume(struct xgb_audio *a, int volume)
{
	unsigned int gain = volume ? 191 - (40 - volume) * 4 : 0;
	int rc = regmap_write(a->codec, 0xa3, gain | (gain << 8));

	if (rc)
		return rc;
	return regmap_update_bits(a->codec, 0xa2, BIT(2) | BIT(3),
				  volume ? 0 : BIT(2) | BIT(3));
}

static int volume_info(struct snd_kcontrol *control, struct snd_ctl_elem_info *info)
{
	info->type = SNDRV_CTL_ELEM_TYPE_INTEGER;
	info->count = 1;
	info->value.integer.min = 0;
	info->value.integer.max = 40;
	return 0;
}

static int volume_get(struct snd_kcontrol *control, struct snd_ctl_elem_value *value)
{
	struct xgb_audio *a = snd_kcontrol_chip(control);

	mutex_lock(&a->mixer_lock);
	value->value.integer.value[0] = a->volume;
	mutex_unlock(&a->mixer_lock);
	return 0;
}

static int volume_put(struct snd_kcontrol *control, struct snd_ctl_elem_value *value)
{
	struct xgb_audio *a = snd_kcontrol_chip(control);
	long volume = value->value.integer.value[0];
	int rc = 0;

	if (volume < 0 || volume > 40)
		return -EINVAL;
	mutex_lock(&a->mixer_lock);
	if (a->volume != volume) {
		rc = a->powered ? dac_volume(a, volume) : 0;
		if (!rc) {
			a->volume = volume;
			rc = 1;
		}
	}
	mutex_unlock(&a->mixer_lock);
	return rc;
}

static const struct snd_kcontrol_new master_volume = {
	.iface = SNDRV_CTL_ELEM_IFACE_MIXER,
	.name = "Master Playback Volume",
	.info = volume_info,
	.get = volume_get,
	.put = volume_put,
};

static const struct snd_pcm_hardware playback = {
	.info = SNDRV_PCM_INFO_INTERLEAVED | SNDRV_PCM_INFO_BLOCK_TRANSFER |
		SNDRV_PCM_INFO_MMAP | SNDRV_PCM_INFO_MMAP_VALID,
	.formats = SNDRV_PCM_FMTBIT_S32_LE, .rates = SNDRV_PCM_RATE_48000,
	.rate_min = 48000, .rate_max = 48000, .channels_min = 2, .channels_max = 2,
	.buffer_bytes_max = 256 * 1024, .period_bytes_min = 1024,
	.period_bytes_max = 32768, .periods_min = 2, .periods_max = 32,
};

static void power_down(struct xgb_audio *a)
{
	int i;
	if (!a->powered)
		return;
	gpio_set_value_cansleep(a->amp, !a->amp_on);
	for (i = 7; i >= 0; i--)
		if (i != 1)
			regmap_write(a->codec, 0xa0 + i, a->old_codec[i]);
	regmap_update_bits(a->codec, 0xc1, BIT(10) | BIT(4), a->old_cmu);
	for (i = ARRAY_SIZE(codec_route) - 1; i >= 0; i--)
		regmap_update_bits(a->codec, codec_route[i].reg,
				   codec_route[i].mask, a->old_route[i]);
	writel(0xc00, a->i2s);
	writel(0, a->i2s + 4);
	for (i = ARRAY_SIZE(a->clocks) - 1; i >= 0; i--)
		clk_disable_unprepare(a->clocks[i]);
	a->powered = false;
}

static int power_up(struct xgb_audio *a)
{
	/* Mute the external PA while the codec bias settles. Values are from
	 * the board's native stereo 48 kHz path, including the analog routing. */
	static const struct { u8 reg; u16 val; } setup[] = {
		{0xa5,0x005c}, {0xa0,0x22}, {0xa2,0x23}, {0xa3,0xbebe},
		{0xa4,0x26b3}, {0xa6,0x8013}, {0xa7,0x26bc},
	};
	unsigned int val;
	int i, rc;
	for (i = 0; i < 8; i++) {
		rc = regmap_read(a->codec, 0xa0 + i, &val);
		if (rc) return rc;
		a->old_codec[i] = val;
	}
	rc = regmap_read(a->codec, 0xc1, &val);
	if (rc) return rc;
	a->old_cmu = val;
	for (i = 0; i < ARRAY_SIZE(codec_route); i++) {
		rc = regmap_read(a->codec, codec_route[i].reg, &val);
		if (rc) return rc;
		a->old_route[i] = val;
	}
	rc = clk_set_rate(a->clocks[0], 49152000);
	for (i = 1; !rc && i <= 2; i++)
		rc = clk_set_rate(a->clocks[i], 12288000);
	if (rc) return rc;
	for (i = 0; i < ARRAY_SIZE(a->clocks); i++) {
		rc = clk_prepare_enable(a->clocks[i]);
		if (rc) {
			while (i--) clk_disable_unprepare(a->clocks[i]);
			return rc;
		}
	}
	a->powered = true;
	writel(0xc00, a->i2s);
	writel(0, a->i2s + 4);
	writel(0x169b, a->i2s + 4);
	writel(0xc03, a->i2s);
	rc = regmap_update_bits(a->codec, 0xc1, BIT(4), 0);
	if (!rc)
		rc = regmap_update_bits(a->codec, 0xc1, BIT(10), BIT(10));
	if (!rc)
		rc = regmap_update_bits(a->codec, 0xc1, BIT(4), BIT(4));
	for (i = 0; !rc && i < ARRAY_SIZE(codec_route); i++)
		rc = regmap_update_bits(a->codec, codec_route[i].reg,
					codec_route[i].mask, codec_route[i].value);
	for (i = 0; !rc && i < ARRAY_SIZE(setup); i++)
		rc = regmap_write(a->codec, setup[i].reg, setup[i].val);
	if (!rc)
		rc = regmap_update_bits(a->codec, 0xa8, 0x03c0, 0x0000);
	if (!rc)
		rc = regmap_update_bits(a->codec, 0xaa, 0x00df, 0x00c2);
	if (!rc)
		rc = regmap_update_bits(a->codec, 0xab, 0xff07, 0xdd00);
	if (!rc) {
		msleep(50);
		rc = regmap_write(a->codec, 0xa7, 0x26bf);
	}
	if (!rc)
		rc = dac_volume(a, a->volume);
	if (!rc)
		rc = regmap_write(a->codec, 0xa5, 0x0440 | (a->volume & 0x3f));
	if (rc) power_down(a);
	else gpio_set_value_cansleep(a->amp, a->amp_on);
	return rc;
}

static void audio_dma_cb(void *data)
{
	struct xgb_audio *a = data;
	struct snd_pcm_substream *s;
	unsigned long flags;

	spin_lock_irqsave(&a->lock, flags);
	s = a->stream;
	spin_unlock_irqrestore(&a->lock, flags);
	if (s)
		snd_pcm_period_elapsed(s);
}

static int pcm_open(struct snd_pcm_substream *s)
{
	struct xgb_audio *a = snd_pcm_substream_chip(s);
	int rc;
	s->runtime->hw = playback;
	rc = snd_pcm_hw_constraint_integer(s->runtime, SNDRV_PCM_HW_PARAM_PERIODS);
	if (rc < 0)
		return rc;
	mutex_lock(&a->mixer_lock);
	rc = power_up(a);
	mutex_unlock(&a->mixer_lock);
	return rc;
}
static int pcm_close(struct snd_pcm_substream *s)
{
	struct xgb_audio *a = snd_pcm_substream_chip(s);

	mutex_lock(&a->mixer_lock);
	power_down(a);
	mutex_unlock(&a->mixer_lock);
	return 0;
}
static int pcm_params(struct snd_pcm_substream *s, struct snd_pcm_hw_params *p)
{
	return snd_pcm_lib_malloc_pages(s, params_buffer_bytes(p));
}
static int pcm_hw_free(struct snd_pcm_substream *s)
{
	struct xgb_audio *a = snd_pcm_substream_chip(s);
	dmaengine_terminate_all(a->tx_chan);
	return snd_pcm_lib_free_pages(s);
}
static int pcm_prepare(struct snd_pcm_substream *s)
{
	struct xgb_audio *a = snd_pcm_substream_chip(s);
	struct dma_slave_config cfg = {
		.direction = DMA_MEM_TO_DEV,
		.dst_addr = a->fifo,
		.dst_addr_width = DMA_SLAVE_BUSWIDTH_4_BYTES,
		.dst_maxburst = 1,
	};
	return dmaengine_slave_config(a->tx_chan, &cfg);
}
static int pcm_trigger(struct snd_pcm_substream *s, int cmd)
{
	struct xgb_audio *a = snd_pcm_substream_chip(s);
	struct dma_async_tx_descriptor *desc;
	unsigned long flags;
	int rc = 0;

	spin_lock_irqsave(&a->lock, flags);
	switch (cmd) {
	case SNDRV_PCM_TRIGGER_START:
		desc = dmaengine_prep_dma_cyclic(a->tx_chan, s->runtime->dma_addr,
						 snd_pcm_lib_buffer_bytes(s),
						 snd_pcm_lib_period_bytes(s),
						 DMA_MEM_TO_DEV, DMA_PREP_INTERRUPT);
		if (!desc) {
			rc = -ENOMEM;
			break;
		}
		desc->callback = audio_dma_cb;
		desc->callback_param = a;
		a->stream = s;
		a->cookie = dmaengine_submit(desc);
		if (dma_submit_error(a->cookie)) {
			a->stream = NULL;
			rc = -EIO;
			break;
		}
		dma_async_issue_pending(a->tx_chan);
		break;
	case SNDRV_PCM_TRIGGER_STOP:
		a->stream = NULL;
		dmaengine_terminate_all(a->tx_chan);
		break;
	default:
		rc = -EINVAL;
	}
	spin_unlock_irqrestore(&a->lock, flags);
	return rc;
}
static snd_pcm_uframes_t pcm_pointer(struct snd_pcm_substream *s)
{
	struct xgb_audio *a = snd_pcm_substream_chip(s);
	struct dma_tx_state st;
	size_t buf_bytes = snd_pcm_lib_buffer_bytes(s);
	enum dma_status status;

	status = dmaengine_tx_status(a->tx_chan, a->cookie, &st);
	if (status == DMA_SUCCESS || st.residue > buf_bytes)
		return 0;
	return bytes_to_frames(s->runtime, buf_bytes - st.residue) %
	       s->runtime->buffer_size;
}
static struct snd_pcm_ops pcm_ops = {
	.open = pcm_open, .close = pcm_close, .ioctl = snd_pcm_lib_ioctl,
	.hw_params = pcm_params, .hw_free = pcm_hw_free,
	.prepare = pcm_prepare, .trigger = pcm_trigger, .pointer = pcm_pointer,
};

static int speaker_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct device_node *codec, *pmic_node;
	struct i2c_client *pmic;
	struct resource *regs;
	struct snd_card *card;
	struct snd_pcm *pcm;
	struct xgb_audio *a;
	enum of_gpio_flags polarity;
	int rc, i;
	static const char * const names[] = { "audio_pll", "i2srx", "i2stx" };

	rc = snd_card_create(-1, "XGB35", THIS_MODULE, sizeof(*a), &card);
	if (rc)
		return rc;
	a = card->private_data;
	a->card = card;
	a->volume = 40;
	mutex_init(&a->mixer_lock);
	spin_lock_init(&a->lock);

	regs = platform_get_resource_byname(pdev, IORESOURCE_MEM, "regs");
	a->i2s = devm_ioremap_resource(dev, regs);
	if (IS_ERR(a->i2s)) { rc = PTR_ERR(a->i2s); goto fail; }
	a->fifo = regs->start + 8;

	a->tx_chan = dma_request_slave_channel(dev, "tx");
	if (!a->tx_chan) {
		rc = -EPROBE_DEFER;
		goto fail;
	}

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		a->clocks[i] = devm_clk_get(dev, names[i]);
		if (IS_ERR(a->clocks[i])) { rc = PTR_ERR(a->clocks[i]); goto put_dma; }
	}
	codec = of_find_compatible_node(NULL, NULL, "actions,atc2603c-audio");
	if (!codec) { rc = -ENODEV; goto put_dma; }
	a->amp = of_get_named_gpio_flags(codec, "speaker_en_gpios", 0, &polarity);
	pmic_node = of_get_parent(codec);
	of_node_put(codec);
	if (a->amp < 0) {
		of_node_put(pmic_node);
		rc = a->amp;
		goto put_dma;
	}
	pmic = of_find_i2c_device_by_node(pmic_node);
	of_node_put(pmic_node);
	a->pmic = pmic ? &pmic->dev : NULL;
	a->amp_on = !(polarity & OF_GPIO_ACTIVE_LOW);
	rc = devm_gpio_request_one(dev, a->amp, a->amp_on ? GPIOF_OUT_INIT_LOW :
				   GPIOF_OUT_INIT_HIGH, "speaker enable");
	if (rc) goto put_pmic;

	a->codec = a->pmic ? dev_get_regmap(a->pmic, NULL) : NULL;
	if (!a->codec) { rc = -EPROBE_DEFER; goto put_pmic; }

	rc = snd_pcm_new(card, "I2S0", 0, 1, 0, &pcm);
	if (rc) goto put_pmic;
	rc = snd_ctl_add(card, snd_ctl_new1(&master_volume, a));
	if (rc) goto put_pmic;
	pcm->private_data = a;
	snd_pcm_set_ops(pcm, SNDRV_PCM_STREAM_PLAYBACK, &pcm_ops);
	dev->coherent_dma_mask = DMA_BIT_MASK(32);
	if (!dev->dma_mask) dev->dma_mask = &dev->coherent_dma_mask;
	rc = snd_pcm_lib_preallocate_pages_for_all(pcm, SNDRV_DMA_TYPE_DEV,
			dev, 32 * 1024, playback.buffer_bytes_max);
	if (rc) goto put_pmic;

	strlcpy(card->driver, "XGB35", sizeof(card->driver));
	strlcpy(card->shortname, "XGB35 speaker", sizeof(card->shortname));
	strlcpy(card->longname, "XGB35 ATC2603C stereo playback", sizeof(card->longname));
	strlcpy(pcm->name, "I2S0 DAC", sizeof(pcm->name));
	snd_card_set_dev(card, dev);

	rc = snd_card_register(card);
	if (!rc) { platform_set_drvdata(pdev, a); return 0; }

put_pmic:
	if (a->pmic)
		put_device(a->pmic);
put_dma:
	dma_release_channel(a->tx_chan);
fail:
	snd_card_free(card);
	return rc;
}
static int speaker_remove(struct platform_device *pdev)
{
	struct xgb_audio *a = platform_get_drvdata(pdev);
	struct device *pmic = a->pmic;
	struct dma_chan *tx_chan = a->tx_chan;

	dmaengine_terminate_all(tx_chan);
	snd_card_free(a->card);
	dma_release_channel(tx_chan);
	put_device(pmic);
	return 0;
}
static const struct of_device_id match[] = {{ .compatible = "actions,ats3605-audio-i2s" }, {}};
static struct platform_driver speaker_driver = {
	.driver = { .name = "xgb35-speaker", .of_match_table = match, .owner = THIS_MODULE,
		    .suppress_bind_attrs = true },
	.probe = speaker_probe, .remove = speaker_remove,
};
module_platform_driver(speaker_driver);
MODULE_LICENSE("GPL");
