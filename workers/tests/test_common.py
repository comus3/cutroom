import argparse
import os

import _common as c
import pytest


def test_part_path_keeps_the_extension():
    assert c.part_path("/a/b/out.mp4") == "/a/b/out.part.mp4"
    assert c.part_path("out.npz") == "out.part.npz"
    assert c.part_path("noext") == "noext.part"


def test_output_commits_and_refuses_overwrite(tmp_path):
    target = tmp_path / "o.txt"
    with c.Output(str(target)) as out:
        assert out.part == str(tmp_path / "o.part.txt")
        with open(out.part, "w") as handle:
            handle.write("x")
        assert not target.exists()
    assert target.read_text() == "x"
    assert not (tmp_path / "o.part.txt").exists()
    with pytest.raises(c.WorkerError, match="--force"):
        c.Output(str(target))
    with c.Output(str(target), force=True) as out, open(out.part, "w") as handle:
        handle.write("y")
    assert target.read_text() == "y"


def test_output_leaves_nothing_after_a_failure(tmp_path):
    target = tmp_path / "o.bin"
    with pytest.raises(RuntimeError), c.Output(str(target)) as out:
        with open(out.part, "w") as handle:
            handle.write("half")
        raise RuntimeError("boom")
    assert os.listdir(tmp_path) == []


def test_output_creates_parent_and_rejects_directory(tmp_path):
    out = c.Output(str(tmp_path / "new" / "dir" / "f.mp4"))
    assert os.path.isdir(tmp_path / "new" / "dir")
    assert out.part.endswith("f.part.mp4")
    with pytest.raises(c.WorkerError, match="directory"):
        c.Output(str(tmp_path))


def test_progress_is_rate_limited_and_ends_with_the_total(capsys):
    p = c.Progress(1000, interval=10.0)
    for i in range(1, 1001):
        p.update(i)
    p.finish()
    lines = capsys.readouterr().err.strip().splitlines()
    assert lines[0] == "@progress 1 1000"
    assert lines[-1] == "@progress 1000 1000"
    assert len(lines) == 2


def test_progress_total_grows_when_the_estimate_was_low(capsys):
    p = c.Progress(2, interval=0.0)
    p.update(1)
    p.update(3)
    p.finish()
    lines = capsys.readouterr().err.strip().splitlines()
    assert lines == ["@progress 1 2", "@progress 3 3"]


def test_progress_with_unknown_total(capsys):
    p = c.Progress(0, interval=0.0)
    p.update(5)
    p.finish()
    assert capsys.readouterr().err.strip().splitlines() == ["@progress 5 5"]


def test_progress_never_touches_stdout(capsys):
    c.Progress(1).update(1)
    assert capsys.readouterr().out == ""


def test_parse_curve_single_number_and_points():
    assert c.parse_curve("0.5") == [(0.0, 0.5)]
    assert c.parse_curve(" 0:0 , 10:1 ") == [(0.0, 0.0), (10.0, 1.0)]


@pytest.mark.parametrize("bad", ["", "a", "0:0,0:1", "5:1,2:0", "1:x", "0;1", "0:0,10"])
def test_parse_curve_rejects_bad_input(bad):
    with pytest.raises(c.WorkerError):
        c.parse_curve(bad)


def test_curve_value_is_piecewise_linear_and_clamped():
    pts = c.parse_curve("0:0,10:0,20:1,40:0.5")
    assert c.curve_value(pts, -5) == 0
    assert c.curve_value(pts, 5) == 0
    assert c.curve_value(pts, 15) == pytest.approx(0.5)
    assert c.curve_value(pts, 20) == 1
    assert c.curve_value(pts, 30) == pytest.approx(0.75)
    assert c.curve_value(pts, 99) == 0.5
    assert c.curve_value(c.parse_curve("0.3"), 1234) == 0.3


def test_vram_fraction_is_capped():
    assert c.vram_fraction("0.8") == 0.8
    for bad in ("0.81", "0", "-1", "x", "1"):
        with pytest.raises(argparse.ArgumentTypeError):
            c.vram_fraction(bad)


def test_cap_vram_refuses_above_cap_and_ignores_cpu():
    class FakeCuda:
        calls: list[float] = []  # noqa: RUF012

        def set_per_process_memory_fraction(self, f):
            self.calls.append(f)

    class FakeTorch:
        cuda = FakeCuda()

    c.cap_vram(FakeTorch, 0.3, "cuda")
    assert FakeTorch.cuda.calls == [0.3]
    c.cap_vram(FakeTorch, 0.3, "cpu")
    assert FakeTorch.cuda.calls == [0.3]
    with pytest.raises(c.WorkerError):
        c.cap_vram(FakeTorch, 0.95, "cuda")


def test_pick_device_needs_cuda():
    class T:
        class cuda:
            @staticmethod
            def is_available():
                return False

    assert c.pick_device(T, "cpu") == "cpu"
    with pytest.raises(c.WorkerError, match="CUDA"):
        c.pick_device(T, "cuda")


def test_need_reports_a_missing_module():
    with pytest.raises(c.WorkerError, match=r"this worker needs not_a_real_module_xyz \(see workers/README.md\)"):
        c.need("not_a_real_module_xyz")
    assert c.need("json").dumps


def test_worker_parser_error_format(capsys):
    p = c.make_parser("x", "d")
    p.add_argument("a")
    with pytest.raises(SystemExit) as info:
        p.parse_args([])
    assert info.value.code == 2
    assert capsys.readouterr().err.startswith("error: ")


def test_check_flag_makes_positionals_optional():
    p = c.make_parser("x", "d")
    p.add_argument("input")
    c.add_check(p)
    assert c.parse_args(p, ["--check"]).input is None
    with pytest.raises(SystemExit):
        c.parse_args(c.make_parser("y", "d"), ["--nope"])


def test_run_worker_turns_errors_into_exit_codes(capsys):
    def failing():
        raise c.WorkerError("bad thing")

    with pytest.raises(SystemExit) as info:
        c.run_worker(failing)
    assert info.value.code == 1
    assert capsys.readouterr().err.strip() == "error: bad thing"

    def missing():
        raise FileNotFoundError(2, "No such file", "/x/y")

    with pytest.raises(SystemExit):
        c.run_worker(missing)
    assert "error: file not found: /x/y" in capsys.readouterr().err
    with pytest.raises(SystemExit) as info:
        c.run_worker(lambda: 0)
    assert info.value.code == 0


def test_run_worker_does_not_hide_programming_errors():
    def broken():
        raise ZeroDivisionError

    with pytest.raises(ZeroDivisionError):
        c.run_worker(broken)


def test_run_worker_maps_gpu_out_of_memory(capsys):
    class OutOfMemoryError(RuntimeError):
        pass

    def oom():
        raise OutOfMemoryError

    with pytest.raises(SystemExit) as info:
        c.run_worker(oom)
    assert info.value.code == 1
    assert "out of GPU memory" in capsys.readouterr().err


def test_finish_prints_done(capsys):
    assert c.finish("/some/path.mp4") == 0
    assert capsys.readouterr().out == "done /some/path.mp4\n"


def test_resolve_model_prefers_argument_then_environment(tmp_path, monkeypatch):
    a = tmp_path / "a.bin"
    b = tmp_path / "b.bin"
    a.write_text("1")
    b.write_text("2")
    monkeypatch.setenv("CUTROOM_TEST_MODEL", str(b))
    assert c.resolve_model(str(a), "CUTROOM_TEST_MODEL", "model") == str(a)
    assert c.resolve_model(None, "CUTROOM_TEST_MODEL", "model") == str(b)
    monkeypatch.delenv("CUTROOM_TEST_MODEL")
    with pytest.raises(c.WorkerError, match="CUTROOM_TEST_MODEL"):
        c.resolve_model(None, "CUTROOM_TEST_MODEL", "model")
    with pytest.raises(c.WorkerError, match="not found"):
        c.resolve_model(str(tmp_path / "nope"), "CUTROOM_TEST_MODEL", "model")


def test_torchvision_weights_never_download(tmp_path, monkeypatch):
    monkeypatch.setenv("TORCH_HOME", str(tmp_path))
    monkeypatch.delenv("CUTROOM_TEST_W", raising=False)
    with pytest.raises(c.WorkerError, match="place w.pth"):
        c.resolve_torchvision_weights(None, "CUTROOM_TEST_W", "w.pth", "weights")
    cache = tmp_path / "hub" / "checkpoints"
    cache.mkdir(parents=True)
    (cache / "w.pth").write_text("x")
    assert c.resolve_torchvision_weights(None, "CUTROOM_TEST_W", "w.pth", "weights") == str(cache / "w.pth")


def test_require_file(tmp_path):
    with pytest.raises(c.WorkerError, match="input is required"):
        c.require_file(None)
    with pytest.raises(c.WorkerError, match="not found"):
        c.require_file(str(tmp_path / "x"))
    f = tmp_path / "f"
    f.write_text("")
    assert c.require_file(str(f)) == str(f)
