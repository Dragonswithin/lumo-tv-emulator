# SPDX-License-Identifier: GPL-2.0-or-later
"""Check the MP4 track matrices and the samples as a player should present them."""

import json
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from tools.sideways_clips import CLIPS, COLORS, bits, generate


class SidewaysClips(unittest.TestCase):
    def test_codes(self):
        codes = {}
        for clip in CLIPS:
            for frame in range(clip.count):
                code = int("".join(map(str, bits(clip, frame))), 2)
                self.assertEqual((code >> 9, code >> 5 & 15), (frame, clip.number))
                codes[code] = (clip, frame)
        self.assertEqual(len(codes), sum(clip.count for clip in CLIPS))
        for code in codes:
            for bit in range(18):
                self.assertNotIn(code ^ (1 << bit), codes)

    @unittest.skipUnless(shutil.which("ffmpeg") and shutil.which("ffprobe"), "Needs FFmpeg and ffprobe")
    def test_movies(self):
        for clip in CLIPS:
            with self.subTest(name=clip.name), tempfile.TemporaryDirectory() as folder:
                path = Path(folder) / f"{clip.name}.mp4"
                generate(clip, path)
                self.check_streams(clip, path)
                self.check_pictures(clip, path)
                self.check_tones(path)

    def check_streams(self, clip, path):
        fields = ("stream=codec_name,width,height,has_b_frames,avg_frame_rate,nb_frames,channels,sample_rate"
                  ":stream_side_data=rotation:frame=media_type,pts_time")
        report = json.loads(subprocess.check_output(
            ["ffprobe", "-v", "error", "-skip_frame", "nokey", "-show_entries", fields, "-of", "json", path],
            timeout=30))
        video, audio = report["streams"]
        self.assertEqual((video["codec_name"], video["width"], video["height"], video["has_b_frames"]),
                         ("h264", clip.width, clip.height, 0))
        self.assertEqual((video["avg_frame_rate"], int(video["nb_frames"])), (f"{clip.fps}/1", clip.count))
        angles = [row["rotation"] % 360 for row in video.get("side_data_list", ()) if "rotation" in row]
        self.assertEqual(angles, [clip.angle] if clip.angle else [])
        keys = [float(f["pts_time"]) for f in report["frames"] if f["media_type"] == "video"]
        self.assertEqual(keys, [0, 1, 2, 3])
        self.assertEqual((audio["codec_name"], audio["channels"], audio["sample_rate"]), ("aac", 2, "48000"))
        trace = subprocess.run(["ffmpeg", "-hide_banner", "-i", path, "-map", "0:v", "-c", "copy", "-bsf:v",
                                "trace_headers", "-frames:v", "1", "-f", "null", "-"],
                               stderr=subprocess.PIPE, check=True, text=True, timeout=30)
        self.assertRegex(trace.stderr, r"max_num_ref_frames\s+010 = 1\b")

    def check_pictures(self, clip, path):
        # Honor the track matrix, then sample percentage coordinates in the upright picture.
        raw = subprocess.check_output(["ffmpeg", "-v", "error", "-threads", "2", "-i", path, "-filter_threads", "1",
                                       "-vf", "scale=100:100:flags=neighbor", "-pix_fmt", "rgb24",
                                       "-f", "rawvideo", "-"], timeout=30)
        self.assertEqual(len(raw), clip.count * 30000)
        for frame in range(clip.count):
            start = 30000 * frame
            row = tuple(int(raw[start + 3 * (5028 + (5 * i + 1) // 2)] > 128) for i in range(18))
            self.assertEqual(row, bits(clip, frame))
            for (x, y), color in zip(((12, 12), (87, 12), (87, 87), (12, 87)), COLORS):
                offset = start + 3 * (100 * y + x)
                for sample, expected in zip(raw[offset:offset + 3], color):
                    self.assertAlmostEqual(sample, expected, delta=10)

    def check_tones(self, path):
        audio = subprocess.check_output(["ffmpeg", "-v", "error", "-i", path, "-map", "0:a", "-ac", "1",
                                         "-f", "u8", "-"], timeout=30)
        self.assertGreaterEqual(len(audio), 4 * 48000)
        for start in range(0, 4 * 48000, 48000):
            self.assertGreater(max(audio[start + 500:start + 3400]), 135)
            self.assertLess(max(audio[start + 4500:start + 47500]), 132)
