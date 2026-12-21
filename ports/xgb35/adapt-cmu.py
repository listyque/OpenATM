# SPDX-License-Identifier: MIT
"""Adapt the early ATS3605 clock and reset providers to Linux 7.3."""

from pathlib import Path
import sys

path = Path(sys.argv[1])
source = path.read_text()
for name in ("core", "audio", "uart"):
    anchor = f"static const struct clk_ops {name}_ops = {{"
    callback = f".round_rate = {name}_round"
    assert source.count(anchor) == 1 and source.count(callback) == 1
    handler = f"""static int {name}_determine(struct clk_hw *hw, struct clk_rate_request *req)
{{
\tlong rate = {name}_round(hw, req->rate, &req->best_parent_rate);

\tif (rate < 0)
\t\treturn rate;
\treq->rate = rate;
\treturn 0;
}}

"""
    source = source.replace(anchor, handler + anchor)
    source = source.replace(callback, f".determine_rate = {name}_determine")

node = '\tstruct device_node *np = of_find_compatible_node(NULL, NULL, "actions,ats3605-reset");'
register = "\treturn reset_controller_register(&resets);"
assert source.count(node) == 1 and source.count(register) == 1
source = source.replace(node, node + "\n\tint ret;\n")
source = source.replace(register, """\tret = reset_controller_register(&resets);
\tif (ret) {
\t\tiounmap(reset_regs);
\t\tof_node_put(np);
\t\treturn ret;
\t}
\t/* This provider registers before platform drivers are bound. */
\tfwnode_dev_initialized(of_fwnode_handle(np), true);
\treturn 0;""")
path.write_text(source)
