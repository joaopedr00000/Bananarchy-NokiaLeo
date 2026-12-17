#!/bin/sh
# configversion: 615d3d009ed6b473a5a8cc5f2f4d82a4
# SPDX-License-Identifier: AGPL-3.0-only
# Copyright 2022 Sxmo Contributors

sxmo_jobs.sh stop idle_locker 2>/dev/null || true
sxmo_state.sh set lock &
