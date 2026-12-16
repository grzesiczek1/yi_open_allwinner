// netcore: compiled-network loader/runner (see netcore.c)
#pragma once
#include <stdint.h>
extern uint32_t net_hd[16];	/* program header: magic, version, arena, wsize, x1size, nluts, nops,
				   in_off, in_line, in_surf, in_w, in_h, nout, f32 out_scale[3] */
extern uint32_t (*net_outs)[6];	/* nout x (off, line, surf, c, h, w) */
extern int8_t *net_A;		/* arena (uncached) */
double net_now_ms(void);
int net_load(const char *path, int stop_after_op);	/* -1 = whole network */
int net_run(double *npu_ms, double *cpu_ms);		/* input already in the arena */
void net_unload(void);					/* frees everything, closes /dev/npu */
