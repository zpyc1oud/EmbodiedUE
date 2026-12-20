import numpy as np

from kinegen.core.inputs import HeightMap


def test_height_output_is_ground_relative_to_sensor_in_both_backends() -> None:
    grid = HeightMap(output="height", start_height_m=0.6, end_depth_m=1.0)
    scan = grid.resolve("scan")
    assert scan.fields[0].name == "input.scan.height"
    assert scan.spec.parameters["output"] == "height"
    raster = np.zeros((1, 200, 200), dtype=np.float32)
    raster[0, :, 110:] = 0.3
    pose = np.array([[0, 0, 0.18, 0, 0, 0, 1]], dtype=np.float32)
    values, valid = grid.sample_local(raster, np.array([0]), pose, cell_size_m=0.01)
    assert valid.all()
    expected = np.tile([-0.18] * 9 + [0.12] * 8, 11)
    np.testing.assert_allclose(values[0], expected, atol=1e-6)
