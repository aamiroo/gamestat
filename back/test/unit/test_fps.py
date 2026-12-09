
from dataclasses import dataclass
from unittest.mock import Mock, patch

import fps


@dataclass
class FakeStatus:
    fps: float
    average_fps: float
    frame_time_ms: float
    p99_frame_time_ms: float
    p999_frame_time_ms: float
    fps_1_low: float
    fps_01_low: float


def setup_function():
    fps._collector = None
    fps._analyzer = None
    fps._latest_status = None
    fps._latest_event_time = 0.0


@patch("fps.FrameCollector")
@patch("fps.FrameAnalyzer")
def test_start_capture_success(mock_analyzer, mock_collector):
    fps.start_capture()

    mock_analyzer.assert_called_once_with()
    mock_collector.assert_called_once_with(on_event=fps._on_event)
    mock_collector.return_value.start.assert_called_once_with()

    assert fps._analyzer == mock_analyzer.return_value
    assert fps._collector == mock_collector.return_value


@patch("fps.FrameCollector")
@patch("fps.FrameAnalyzer")
def test_start_capture_already_started(mock_analyzer, mock_collector):
    existing_collector = Mock()
    fps._collector = existing_collector

    fps.start_capture()

    mock_analyzer.assert_not_called()
    mock_collector.assert_not_called()
    existing_collector.start.assert_not_called()


def test_on_event_with_status():
    status = FakeStatus(
        fps=120.0,
        average_fps=115.0,
        frame_time_ms=8.33,
        p99_frame_time_ms=10.0,
        p999_frame_time_ms=12.0,
        fps_1_low=100.0,
        fps_01_low=90.0
    )

    fps._analyzer = Mock()
    fps._analyzer.add.return_value = status

    with patch("fps.time.monotonic", return_value=100.0):
        fps._on_event(Mock())

    assert fps._latest_status == {
        "fps": 120.0,
        "average_fps": 115.0,
        "frame_time_ms": 8.33,
        "p99_frame_time_ms": 10.0,
        "p999_frame_time_ms": 12.0,
        "fps_1_low": 100.0,
        "fps_01_low": 90.0
    }
    assert fps._latest_event_time == 100.0


def test_on_event_without_status():
    fps._analyzer = Mock()
    fps._analyzer.add.return_value = None

    fps._latest_status = {"fps": 60.0}
    fps._latest_event_time = 50.0

    with patch("fps.time.monotonic", return_value=100.0):
        fps._on_event(Mock())

    assert fps._latest_status == {"fps": 60.0}
    assert fps._latest_event_time == 50.0


@patch("fps.start_capture")
def test_fps_info_without_status(mock_start_capture):
    with patch("fps.time.monotonic", return_value=100.0):
        result = fps.fps_info()

    mock_start_capture.assert_called_once_with()

    assert result == {
        "available": False,
        "fps": None,
        "average_fps": None,
        "frame_time_ms": None,
        "p99_frame_time_ms": None,
        "p999_frame_time_ms": None,
        "fps_1_low": None,
        "fps_01_low": None
    }


@patch("fps.start_capture")
def test_fps_info_with_stale_status(mock_start_capture):
    fps._latest_status = {"fps": 120.0}
    fps._latest_event_time = 90.0

    with patch("fps.time.monotonic", return_value=93.0):
        result = fps.fps_info()

    assert result == {
        "available": False,
        "fps": None,
        "average_fps": None,
        "frame_time_ms": None,
        "p99_frame_time_ms": None,
        "p999_frame_time_ms": None,
        "fps_1_low": None,
        "fps_01_low": None
    }


@patch("fps.start_capture")
def test_fps_info_with_fresh_status(mock_start_capture):
    fps._latest_status = {
        "fps": 120.0,
        "average_fps": 115.0,
        "frame_time_ms": 8.33,
        "p99_frame_time_ms": 10.0,
        "p999_frame_time_ms": 12.0,
        "fps_1_low": 100.0,
        "fps_01_low": 90.0
    }
    fps._latest_event_time = 100.0

    with patch("fps.time.monotonic", return_value=101.0):
        result = fps.fps_info()

    mock_start_capture.assert_called_once_with()

    assert result == {
        "available": True,
        **fps._latest_status
    }
