"""Replay identical scrolling pixels through a local socket pair, with and without CopyRect."""
import argparse
import contextlib
import json
import math
import statistics
import sys

from PIL import ImageFont
from test_vnc_scroll_fixture import replay
from vnc_scroll_fixture import RGB565, RGB888, run_session, scroll_tiles


def compare(fmt, frames):
    measurements = {False: [], True: []}
    reference = None
    for copy in (False, True, True, False):
        tiles = scroll_tiles(ImageFont.load_default())
        samples = []
        def observe(incremental, size, elapsed):
            if incremental:
                samples.append((size, elapsed))
        def serve(peer):
            run_session(peer, tiles, .032, offer_scroll_copy=True, mbps=18,
                        show_counter=True, on_update=observe)
        with contextlib.redirect_stdout(sys.stderr):
            hashes, copies = replay(serve, fmt, copy, frames=frames)
        assert copies > 0 if copy else copies == 0
        if reference is None:
            reference = hashes
        assert hashes == reference, "the reconstructed pixels differ"
        assert len(samples) == frames - 1
        measurements[copy].extend(samples)
    result = {}
    for copy, samples in measurements.items():
        sizes, times = zip(*samples)
        result['copy_zrle' if copy else 'zrle'] = {
            'incremental_updates': len(samples),
            'mean_rfb_bytes': round(statistics.mean(sizes), 1),
            'p95_request_read_to_write_complete_ms': round(sorted(times)[math.ceil(.95*len(times))-1], 1)
        }
    return result


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--frames', type=int, default=33)
    args = parser.parse_args()
    if args.frames < 9: parser.error('at least 9 frames are required')
    print(json.dumps({fmt[0]: compare(fmt, args.frames) for fmt in (RGB565, RGB888)}, indent=2))
