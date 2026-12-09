/* Forced include (-include) for the Model 1 sound board's 68000: renames the runtime and board globals so a
 * third 68000 links beside the other two. Generated code comes from tools/m68krecomp.py --prefix m1_ --base 0. */
#ifndef M1_NAMES_H
#define M1_NAMES_H
#define snd_io_read              m1_snd_io_read
#define snd_io_write             m1_snd_io_write
#define snd_scheduler            m1_snd_scheduler
#define m68k_bad_entry           m1_m68k_bad_entry
#define m68k_call                m1_m68k_call
#define m68k_event               m1_m68k_event
#define m68k_fatal               m1_m68k_fatal
#define m68k_reset               m1_m68k_reset
#define m68k_rte                 m1_m68k_rte
#define m68k_run                 m1_m68k_run
#define m68k_run_fn              m1_m68k_run_fn
#define m68k_set_sr              m1_m68k_set_sr
#define m68k_stop                m1_m68k_stop
#define m68k_trap                m1_m68k_trap
#define m68k_entries             m1_m68k_entries
#define m68k_entry_count         m1_m68k_entry_count
#endif
