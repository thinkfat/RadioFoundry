// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// The floating-point encoder under other names, so codec2Test can compare the fixed-point one with it.
#define CODEC2_3200_REFERENCE
#define codec2_3200_encode		codec2_3200_encode_reference
#define codec2_3200_encoder_reset	codec2_3200_encoder_reset_reference
#include "codec2/codec2_3200_encode.c"
