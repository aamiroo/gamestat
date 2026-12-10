import unittest
from gamestat_capture import FrameAnalyzer, FrameEvent


def make_event(ts_ns, api="test", event="swap_buffers", result=0, pid=42, source_id=123):
    return FrameEvent(1, api, event, ts_ns, ts_ns + 100_000, result, 1, source_id, pid)


class AnalyzerTests(unittest.TestCase):
    def test_approx_60_fps(self):
        analyzer = FrameAnalyzer(window_seconds=5)
        stats = None
        base = 10_000_000_000
        for i in range(121):
            event = FrameEvent(1, "test", "swap_buffers", base + i * 16_666_667,
                               base + i * 16_666_667 + 100_000, 0, 1, 123, 42)
            stats = analyzer.add(event) or stats
        self.assertIsNotNone(stats)
        self.assertAlmostEqual(stats.fps, 60.0, delta=0.2)
        self.assertAlmostEqual(stats.average_fps, 60.0, delta=0.2)

    def test_first_event_only_seeds_clock(self):
        analyzer = FrameAnalyzer()
        event = FrameEvent(1, "test", "queue_present", 1_000_000, 1_100_000, 0, 1, 123, 42)
        self.assertIsNone(analyzer.add(event))

    def test_constant_120_fps(self):
        analyzer = FrameAnalyzer(window_seconds=5)
        stats = None
        base = 20_000_000_000
        step = 8_333_333  # ~8.333ms
        for i in range(241):
            stats = analyzer.add(make_event(base + i * step)) or stats
        self.assertIsNotNone(stats)
        self.assertAlmostEqual(stats.fps, 120.0, delta=0.5)
        self.assertAlmostEqual(stats.average_fps, 120.0, delta=0.5)
        self.assertAlmostEqual(stats.frame_time_ms, 8.333333, delta=0.05)

    def test_variable_frame_times(self):
        analyzer = FrameAnalyzer(window_seconds=5)
        base = 30_000_000_000
        deltas_ms = [10.0, 20.0, 30.0, 10.0, 20.0, 30.0]
        ts = base
        stats = None
        # seed
        analyzer.add(make_event(ts))
        for d in deltas_ms:
            ts += int(d * 1_000_000)
            stats = analyzer.add(make_event(ts))
        self.assertIsNotNone(stats)
        self.assertEqual(stats.samples, len(deltas_ms))
        self.assertAlmostEqual(stats.frame_time_ms, 30.0, delta=0.001)  # last frame
        expected_avg = 1000.0 * len(deltas_ms) / sum(deltas_ms)
        self.assertAlmostEqual(stats.average_fps, expected_avg, delta=0.001)
        self.assertAlmostEqual(stats.fps, 1000.0 / 30.0, delta=0.001)

    def test_sudden_frame_time_spike(self):
        analyzer = FrameAnalyzer(window_seconds=5)
        base = 40_000_000_000
        ts = base
        analyzer.add(make_event(ts))
        stats = None
        # 99 frames at 16.666ms (60fps)
        for _ in range(99):
            ts += 16_666_667
            stats = analyzer.add(make_event(ts))
        # one spike: 100ms
        ts += 100_000_000
        stats = analyzer.add(make_event(ts))
        self.assertIsNotNone(stats)
        self.assertEqual(stats.samples, 100)
        self.assertAlmostEqual(stats.frame_time_ms, 100.0, delta=0.01)
        self.assertAlmostEqual(stats.fps, 10.0, delta=0.01)
        # 100 samples: p99 index=round(99*0.99)=98 -> 16.666667ms, p999 index=round(99*0.999)=99 -> 100ms
        self.assertAlmostEqual(stats.p99_frame_time_ms, 16.666667, delta=0.01)
        self.assertAlmostEqual(stats.p999_frame_time_ms, 100.0, delta=0.01)
        self.assertAlmostEqual(stats.fps_1_low, 1000.0 / stats.p99_frame_time_ms, delta=0.01)
        self.assertAlmostEqual(stats.fps_01_low, 10.0, delta=0.01)

    def test_very_low_and_high_frame_rates(self):
        # very low (1 FPS)
        low = FrameAnalyzer(window_seconds=10)
        base = 50_000_000_000
        stats = None
        for i in range(5):
            stats = low.add(make_event(base + i * 1_000_000_000)) or stats
        self.assertIsNotNone(stats)
        self.assertAlmostEqual(stats.fps, 1.0, delta=0.001)
        self.assertAlmostEqual(stats.average_fps, 1.0, delta=0.001)

        # very high (500 FPS)
        high = FrameAnalyzer(window_seconds=2)
        base2 = 60_000_000_000
        stats = None
        for i in range(1001):
            stats = high.add(make_event(base2 + i * 2_000_000)) or stats
        self.assertIsNotNone(stats)
        self.assertAlmostEqual(stats.fps, 500.0, delta=1.0)
        self.assertAlmostEqual(stats.average_fps, 500.0, delta=1.0)

    def test_invalid_and_non_monotonic_timestamps(self):
        analyzer = FrameAnalyzer(window_seconds=5)
        base = 70_000_000_000
        self.assertIsNone(analyzer.add(make_event(0)))  # invalid
        analyzer.add(make_event(base))  # seed
        # non-monotonic
        self.assertIsNone(analyzer.add(make_event(base - 1_000_000)))
        # next valid frame after non-monotonic should still work based on original previous
        stats = analyzer.add(make_event(base + 16_666_667))
        self.assertIsNotNone(stats)
        self.assertAlmostEqual(stats.fps, 60.0, delta=0.2)
        self.assertAlmostEqual(stats.frame_time_ms, 16.666667, delta=0.01)

    def test_duplicate_timestamps(self):
        analyzer = FrameAnalyzer(window_seconds=5)
        base = 80_000_000_000
        analyzer.add(make_event(base))
        self.assertIsNone(analyzer.add(make_event(base)))  # duplicate
        stats = analyzer.add(make_event(base + 20_000_000))
        self.assertIsNotNone(stats)
        self.assertAlmostEqual(stats.frame_time_ms, 20.0, delta=0.01)
        self.assertEqual(stats.samples, 1)

    def test_rolling_window_expiration(self):
        analyzer = FrameAnalyzer(window_seconds=1.0, max_samples=10000)
        base = 90_000_000_000
        ts = base
        analyzer.add(make_event(ts))
        # 60 frames at 60fps (1 second worth)
        for _ in range(60):
            ts += 16_666_667
            analyzer.add(make_event(ts))
        # jump forward by 2 seconds with one frame; old samples should expire
        ts += 2_000_000_000
        stats = analyzer.add(make_event(ts))
        self.assertIsNotNone(stats)
        # only the new 2s frame should remain (old ones outside 1s window)
        self.assertEqual(stats.samples, 1)
        self.assertAlmostEqual(stats.frame_time_ms, 2000.0, delta=0.1)

    def test_average_fps_consistency_with_included_samples(self):
        analyzer = FrameAnalyzer(window_seconds=5)
        base = 100_000_000_000
        deltas_ms = [10.0, 20.0, 40.0, 50.0]
        ts = base
        analyzer.add(make_event(ts))
        stats = None
        for d in deltas_ms:
            ts += int(d * 1_000_000)
            stats = analyzer.add(make_event(ts))
        self.assertIsNotNone(stats)
        self.assertEqual(stats.samples, len(deltas_ms))
        expected_avg = 1000.0 * len(deltas_ms) / sum(deltas_ms)
        self.assertAlmostEqual(stats.average_fps, expected_avg, delta=1e-9)
        # also equals 1000/mean
        self.assertAlmostEqual(stats.average_fps, 1000.0 / (sum(deltas_ms) / len(deltas_ms)), delta=1e-9)

    def test_percentiles_with_different_sample_counts(self):
        # 100 samples: 99 at 10ms and 1 at 50ms
        analyzer = FrameAnalyzer(window_seconds=60, max_samples=10000)
        base = 110_000_000_000
        ts = base
        analyzer.add(make_event(ts))
        stats = None
        for _ in range(99):
            ts += 10_000_000
            stats = analyzer.add(make_event(ts))
        ts += 50_000_000
        stats = analyzer.add(make_event(ts))
        self.assertIsNotNone(stats)
        self.assertEqual(stats.samples, 100)
        # nearest-rank: p99 index = round(99*0.99)=98 -> 10ms, p999 index = round(99*0.999)=99 -> 50ms
        self.assertAlmostEqual(stats.p99_frame_time_ms, 10.0, delta=0.001)
        self.assertAlmostEqual(stats.p999_frame_time_ms, 50.0, delta=0.001)
        self.assertAlmostEqual(stats.fps_1_low, 1000.0 / stats.p99_frame_time_ms, delta=0.01)
        self.assertAlmostEqual(stats.fps_01_low, 1000.0 / stats.p999_frame_time_ms, delta=0.01)

        # 20 samples: p99 and p999 differ with enough spread
        small = FrameAnalyzer(window_seconds=60, max_samples=10000)
        ts = base
        small.add(make_event(ts))
        stats = None
        # 18 samples at 10ms, 1 at 20ms, 1 at 40ms
        for _ in range(18):
            ts += 10_000_000
            stats = small.add(make_event(ts))
        ts += 20_000_000
        stats = small.add(make_event(ts))
        ts += 40_000_000
        stats = small.add(make_event(ts))
        self.assertIsNotNone(stats)
        self.assertEqual(stats.samples, 20)
        # p99 index = round(19*0.99)=round(18.81)=19 -> 40ms
        # p999 index = round(19*0.999)=round(18.981)=19 -> 40ms (small sample)
        self.assertAlmostEqual(stats.p99_frame_time_ms, 40.0, delta=0.001)
        self.assertAlmostEqual(stats.p999_frame_time_ms, 40.0, delta=0.001)

        # 1000 samples: p999 gives a distinct high-percentile point
        large = FrameAnalyzer(window_seconds=60, max_samples=10000)
        ts = base
        large.add(make_event(ts))
        stats = None
        for _ in range(990):
            ts += 10_000_000
            stats = large.add(make_event(ts))
        for _ in range(9):
            ts += 30_000_000
            stats = large.add(make_event(ts))
        ts += 100_000_000
        stats = large.add(make_event(ts))
        self.assertIsNotNone(stats)
        self.assertEqual(stats.samples, 1000)
        # sorted: 990x10ms, 9x30ms, 1x100ms
        # p99 index = round(999*0.99)=round(989.01)=989 -> 10ms
        # p999 index = round(999*0.999)=round(998.001)=998 -> 30ms
        self.assertAlmostEqual(stats.p99_frame_time_ms, 10.0, delta=0.001)
        self.assertAlmostEqual(stats.p999_frame_time_ms, 30.0, delta=0.001)

    def test_failed_presentation_events(self):
        analyzer = FrameAnalyzer(window_seconds=5)
        base = 120_000_000_000
        analyzer.add(make_event(base, api="vulkan", event="queue_present", result=0))
        # failed vulkan present (negative result) should be ignored
        self.assertIsNone(analyzer.add(make_event(base + 16_666_667, api="vulkan", event="queue_present", result=-4)))
        # successful present after failure should compute delta from last good present
        stats = analyzer.add(make_event(base + 33_333_334, api="vulkan", event="queue_present", result=0))
        self.assertIsNotNone(stats)
        self.assertAlmostEqual(stats.frame_time_ms, 33.333334, delta=0.01)

        # EGL failed swap (result 0) should be ignored
        egl = FrameAnalyzer(window_seconds=5)
        egl.add(make_event(base, api="opengl-egl", event="swap_buffers", result=1))
        self.assertIsNone(egl.add(make_event(base + 16_666_667, api="opengl-egl", event="swap_buffers", result=0)))
        stats = egl.add(make_event(base + 33_333_334, api="opengl-egl", event="swap_buffers", result=1))
        self.assertIsNotNone(stats)
        self.assertAlmostEqual(stats.frame_time_ms, 33.333334, delta=0.01)

        # GLX result is always 0 in interceptor; must not be filtered
        glx = FrameAnalyzer(window_seconds=5)
        glx.add(make_event(base, api="opengl-glx", event="swap_buffers", result=0))
        stats = glx.add(make_event(base + 16_666_667, api="opengl-glx", event="swap_buffers", result=0))
        self.assertIsNotNone(stats)
        self.assertAlmostEqual(stats.frame_time_ms, 16.666667, delta=0.01)

    def test_multiple_independent_streams(self):
        analyzer = FrameAnalyzer(window_seconds=5)
        base = 130_000_000_000
        # stream A: 60fps
        analyzer.add(make_event(base, api="vulkan", pid=1, source_id=10))
        # stream B: 30fps
        analyzer.add(make_event(base, api="opengl-glx", pid=2, source_id=20))
        stats_a = analyzer.add(make_event(base + 16_666_667, api="vulkan", pid=1, source_id=10))
        stats_b = analyzer.add(make_event(base + 33_333_334, api="opengl-glx", pid=2, source_id=20))
        self.assertIsNotNone(stats_a)
        self.assertIsNotNone(stats_b)
        self.assertAlmostEqual(stats_a.fps, 60.0, delta=0.2)
        self.assertAlmostEqual(stats_b.fps, 30.0, delta=0.2)
        # ensure they didn't mix
        self.assertEqual(stats_a.pid, 1)
        self.assertEqual(stats_b.pid, 2)
        self.assertEqual(stats_a.api, "vulkan")
        self.assertEqual(stats_b.api, "opengl-glx")

    def test_long_running_bounded_memory(self):
        analyzer = FrameAnalyzer(window_seconds=2.0, max_samples=500)
        base = 140_000_000_000
        ts = base
        analyzer.add(make_event(ts))
        stats = None
        # simulate long run: 5000 frames
        for _ in range(5000):
            ts += 10_000_000  # 100 FPS
            stats = analyzer.add(make_event(ts))
        self.assertIsNotNone(stats)
        # bounded by max_samples
        self.assertLessEqual(stats.samples, 500)
        # and window still gives sensible result
        self.assertAlmostEqual(stats.average_fps, 100.0, delta=1.0)
        self.assertAlmostEqual(stats.fps, 100.0, delta=1.0)


if __name__ == "__main__":
    unittest.main()
