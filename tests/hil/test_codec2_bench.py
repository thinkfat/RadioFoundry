# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Paced Codec 2 playback with the RAM-only TX limit set to block."""

import pytest

from rfoundry_debug import DebugLinkError, ST_UNAVAILABLE, STATUS
from rfoundry_hil import skip


@pytest.mark.feature("codec2_bench", optional=True)
@pytest.mark.manual
def test_codec2_live_playback(radio):
    view = radio.view(["core", "features"])
    if view["state"] != "idle" or view["mode"] != "fm" or view.get("scan", "off") != "off":
        skip("state", "select a quiet FM channel and turn off scan and dual watch for Codec 2 playback")
    assert view["txlim"] == "block"
    link = radio.link

    try:
        initial = link.probe_codec2_result()
    except DebugLinkError as exc:
        if exc.status == ST_UNAVAILABLE or STATUS.get(exc.status) == "unknown command":
            skip("not_built", "firmware has no Codec 2 benchmark")
        raise
    if "pcm_underruns" not in initial:
        skip("not_built", "firmware has no paced Codec 2 playback")

    repeats = 15
    link.probe_codec2_live(repeats)
    result = link.probe_codec2_wait(repeats)
    print(result)
    assert result["state"] == 3, result
    assert result["frames"] >= repeats and result["frames"] % repeats == 0, result
    assert result["played_frames"] == result["frames"], result
    if "worst_frame" in result:
        assert 1 <= result["worst_frame"] <= result["frames"], result
        assert sum(result[key] for key in ("worst_spectrum_us", "worst_harmonics_us",
                                          "worst_synthesis_us")) <= result["max_us"], result
        if result["worst_off_cpu_us"] != 0xFFFFFFFF:
            assert 0 < result["max_on_cpu_us"] <= result["max_us"], result
            assert result["max_us"] - result["worst_off_cpu_us"] <= result["max_on_cpu_us"], result
            assert result["late_on_cpu_frames"] <= result["late_frames"], result
    for counter in ("late_frames", "callback_gaps", "pcm_underruns", "queue_timeouts"):
        assert result[counter] == 0, result
