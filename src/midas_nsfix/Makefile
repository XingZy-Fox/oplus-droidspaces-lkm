# SPDX-License-Identifier: GPL-2.0
#
# midas_nsfix - redirect oplus_bsp_midas's find_task_by_vpid() calls to the
# accounting task's group leader so its cpufreq accounting hook does not
# NULL-deref inside a PID namespace.
#
# Built in-tree against a DDK kernel tree, like the other modules in src/.

obj-m += midas_nsfix.o
