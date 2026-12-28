# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
"""Paced Codec 2 playback with the RAM-only TX limit set to block."""

import pytest

from rfoundry_debug import DebugLinkError, ST_UNAVAILABLE, STATUS
from rfoundry_hil import skip


def quiet_link(radio):
    view = radio.view(["core", "features"])
    if view["state"] != "idle" or view["mode"] != "fm" or view.get("scan", "off") != "off":
        skip("state", "select a quiet FM channel and turn off scan and dual watch for Codec 2 playback")
    assert view["txlim"] == "block"
    return radio.link


@pytest.mark.feature("codec2_bench", optional=True,
                     owner="listen for the test speech from the speaker")
@pytest.mark.manual
def test_codec2_live_playback(radio):
    link = quiet_link(radio)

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


@pytest.mark.feature("codec2_bench", optional=True,
                     owner="listen for the test speech, encoded and decoded by the radio")
@pytest.mark.manual
def test_codec2_encoder_loopback(radio):
    link = quiet_link(radio)
    try:
        initial = link.probe_codec2_result()
    except DebugLinkError as exc:
        if exc.status == ST_UNAVAILABLE or STATUS.get(exc.status) == "unknown command":
            skip("not_built", "firmware has no Codec 2 benchmark")
        raise
    if "encode_max_us" not in initial:
        skip("not_built", "firmware has no PCM fixture for Codec 2 encoder timing")

    link.probe_codec2_loopback()
    measured = link.probe_codec2_wait(timeout=180)
    assert measured["state"] == 3 and measured["frames"] > 0, measured
    assert 0 < measured["encode_min_us"] <= measured["encode_max_us"] <= measured["loopback_max_us"], measured
    assert measured["encode_late_frames"] <= measured["frames"], measured
    stage_us = sum(measured[key] for key in ("encode_pitch_us", "encode_lpc_us", "encode_pack_us"))
    assert 0 < stage_us <= measured["encode_total_us"], measured

    link.probe_codec2_start(play=True)
    playback = link.probe_codec2_wait()
    assert playback["state"] == 3 and playback["played_frames"] == measured["frames"], playback
    assert playback["callback_gaps"] == 0, playback


@pytest.mark.feature("codec2_bench", optional=True,
                     owner="speak into the microphone for five seconds, then listen for the recording")
@pytest.mark.manual
def test_codec2_microphone(radio):
    """Speak into the radio for five seconds, then listen."""
    link = quiet_link(radio)
    try:
        initial = link.probe_codec2_result()
    except DebugLinkError as exc:
        if exc.status == ST_UNAVAILABLE or STATUS.get(exc.status) == "unknown command":
            skip("not_built", "firmware has no Codec 2 benchmark")
        raise
    if "mic_frames" not in initial:
        skip("not_built", "firmware has no Codec 2 microphone recording")

    link.probe_codec2_mic(5)
    recorded = link.probe_codec2_wait(timeout=10)
    assert recorded["state"] == 3 and recorded["mic_frames"] == 250, recorded
    assert recorded["mic_peak_in"] > 0, recorded
    for counter in ("mic_lost", "encode_late_frames", "callback_gaps"):
        assert recorded[counter] == 0, recorded

    link.probe_codec2_mic_play()
    playback = link.probe_codec2_wait(timeout=10)
    assert playback["state"] == 3 and playback["played_frames"] == recorded["mic_frames"], playback
    for counter in ("late_frames", "callback_gaps", "pcm_underruns", "queue_timeouts"):
        assert playback[counter] == 0, playback
