"""Stage the existing ATS3605 drivers with the corresponding 6.18 API changes."""
from pathlib import Path
import sys

here = Path(__file__).resolve().parent
legacy = here.parent/"3.10.52"
kernel = Path(sys.argv[1])

def update(path, data):
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)

def replace(text, old, new):
    if text.count(old) != 1:
        raise ValueError(f"ATS3605 port anchor changed: {old!r}")
    return text.replace(old, new)

actions = kernel/"arch/arm/mach-actions"
update(actions/"ats3605-smp.c", (here/"ats3605-smp.c").read_bytes())
update(actions/"ats3605-reset-vector.S", (legacy/"ram-smp/prelinux/reset-vector.S").read_bytes())
cmu = (legacy/"xgb35-cmu.c").read_text().replace("CLK_IS_ROOT | ", "").replace("CLK_IS_ROOT", "0")
update(actions/"ats3605-cmu.c", cmu.encode())
makefile = actions/"Makefile"
rules = ("obj-$(CONFIG_SMP) += ats3605-smp.o ats3605-reset-vector.o\n"
         "obj-y += ats3605-cmu.o\n"
         "obj-$(CONFIG_USB_GADGET) += ats3605-udc.o\n")
make_text = makefile.read_text()
if rules not in make_text:
    makefile.write_text(make_text.rstrip()+"\n\n"+rules)

udc = (legacy/"ram-adb/xgb35-udc.c").read_text()
udc = replace(udc, "#include <asm/unaligned.h>",
              "#include <linux/unaligned.h>\n#include <linux/of.h>\n#include <linux/sched/task_stack.h>")
udc = replace(udc, "r->complete(&e->ep, r);", "usb_gadget_giveback_request(&e->ep, r);")
udc = replace(udc, "static bool irq_live;",
              "static bool tx_dma;\nmodule_param(tx_dma, bool, 0444);\nstatic bool irq_live;")
udc = replace(udc, "if (r->length - r->actual >= e->ep.maxpacket) {",
              "if (tx_dma && r->length - r->actual >= e->ep.maxpacket) {")
udc = replace(udc, "static int stop(struct usb_gadget *g, struct usb_gadget_driver *d)",
              "static int stop(struct usb_gadget *g)")
udc = replace(udc, "static int remove_udc(", "static void remove_udc(")
udc = replace(udc, "usb_del_gadget_udc(&gadget);\n\treturn 0;\n}\nstatic const",
              "usb_del_gadget_udc(&gadget);\n}\nstatic const")
udc = replace(udc, "e->ep.maxpacket = i ? 512 : 64;", """usb_ep_set_maxpacket_limit(&e->ep, i ? 512 : 64);
		e->ep.caps.type_control = !i;
		e->ep.caps.type_bulk = !!i;
		e->ep.caps.dir_in = i != 1;
		e->ep.caps.dir_out = i != 2;""")
update(actions/"ats3605-udc.c", udc.encode())
