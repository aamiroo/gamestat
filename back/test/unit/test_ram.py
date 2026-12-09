
from unittest.mock import patch, Mock

import pytest

from ram import ram_info


@patch("ram.psutil.virtual_memory")
def test_ram_info_success(mock_virtual_memory):
    mock_virtual_memory.return_value = Mock(
        total=16 * (1024 ** 3),
        used=8 * (1024 ** 3),
        available=8 * (1024 ** 3),
        percent=50.0
    )

    result = ram_info()

    assert result == {
        "total": 16.0,
        "used": 8.0,
        "available": 8.0,
        "percent": 50.0
    }


@pytest.mark.parametrize(
    "error",
    [OSError, ValueError, RuntimeError]
)
@patch("ram.psutil.virtual_memory")
def test_ram_info_error(mock_virtual_memory, error, capsys):
    mock_virtual_memory.side_effect = error("Test error")

    assert ram_info() is None

    captured = capsys.readouterr()
    assert "[RAM INFORMATION ERROR]" in captured.out
