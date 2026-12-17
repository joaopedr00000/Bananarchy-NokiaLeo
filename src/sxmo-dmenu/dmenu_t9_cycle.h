/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BANANARCHY_DMENU_T9_CYCLE_H
#define BANANARCHY_DMENU_T9_CYCLE_H

enum { T9_LOWER = 0, T9_SHIFT = 1, T9_UPPER = 2, T9_SYM = 3, T9_NUM = 4 };

static inline void
dmenu_t9_cycle_next(int *io_mode, int *io_layout_idx,
                    int layout_start, int layout_count, int cur_is_cased)
{
  if (!io_mode || !io_layout_idx)
    return;
  if (layout_count < 1)
    layout_count = 1;
  if (layout_start < 0 || layout_start >= layout_count)
    layout_start = 0;
  if (*io_layout_idx < 0 || *io_layout_idx >= layout_count)
    *io_layout_idx = layout_start;

  if (*io_mode == T9_SYM) {
    *io_mode = T9_NUM;
    return;
  }
  if (*io_mode == T9_NUM) {
    *io_layout_idx = layout_start;
    *io_mode = T9_LOWER;
    return;
  }
  if (cur_is_cased) {
    if (*io_mode == T9_LOWER) {
      *io_mode = T9_SHIFT;
      return;
    }
    if (*io_mode == T9_SHIFT) {
      *io_mode = T9_UPPER;
      return;
    }
  }
  int next_lay = (*io_layout_idx + 1) % layout_count;
  if (layout_count > 1 && next_lay != layout_start) {
    *io_layout_idx = next_lay;
    *io_mode = T9_LOWER;
    return;
  }
  *io_layout_idx = layout_start;
  *io_mode = T9_SYM;
}

#endif
