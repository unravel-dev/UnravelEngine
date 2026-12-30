"""Start check: an editor starts on this computer's graphics device, opens a new project and draws a scene.

    python tests/visual/editor_start.py [--config RelWithDebInfo | --bin FOLDER] [--backend NAME] [--renderer NAME]
                                        [--port 27421] [--output FOLDER]

It starts an editor of its own on --port with a new project, which compiles the shaders and scripts the
runtime folder lacks, and checks that:
- the programs of the runtime folder load no library another Mac lacks (macOS only);
- the editor answers, and renders with --backend (Metal, Vulkan, Direct3D 12, ... as the editor names it; any
  real one without it);
- the scene of the default preset draws: the Scene view with two meshes differs from the view without them;
- the editor logged no error.

Output: <bin>/test_results/visual/editor_start/ holds report.txt, scene.png (with the meshes | without them),
screen.png (the whole screen, macOS only) and the editor's logs, and for an editor that did not answer on macOS
the stacks of its threads. An editor that cannot start stays on its failure page: the check reads that from its
output and ends at once. Exit code 0 when every check passes, 1 when one fails, 2 when the test could not run.
"""

import argparse
import shutil
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import visual_check as vc  # noqa: E402

REPOSITORY = Path(__file__).resolve().parents[2]
IS_MACOS = sys.platform == "darwin"
# What a package ships beside the editor (UNRAVEL_PACKAGED_EXECUTABLES in CMakeLists.txt).
PROGRAMS = ["unravel-editor", "unravel-player", "shaderc", "texturec"]
# Where macOS keeps the libraries every Mac has.
SYSTEM_LIBRARY_FOLDERS = ("/usr/lib/", "/System/")
LOG_FILES = ["Log.txt", "CrashLog.txt"]
EDITOR_OUTPUT_FILE = "editor_output.txt"
# How the editor's log marks the failure that ends a start, and what else tells about it.
START_FAILURE_LEVEL = "[critical]"
ERROR_LEVELS = ("[error]", START_FAILURE_LEVEL)
MOST_ERROR_LINES = 20
PROGRESS_SECONDS = 30
# bgfx's renderer that draws nothing, which it falls back to when no other starts.
NO_BACKEND = "Noop"
# A start without compiled shaders compiles all of them, on three cores on GitHub's Macs.
START_TIMEOUT_SECONDS = 900
# The first frames of a view build its pipelines, longer than one capture waits.
DRAW_TIMEOUT_SECONDS = 300
RETRY_SECONDS = 2
TOOL_TIMEOUT_SECONDS = 60
SETTLE_FRAMES = 30
# What the Create Scene dialog offers first.
SCENE_PRESET = "medium"
RENDER_SIZE = (1280, 720)
CAMERA = {"position": [0.0, 1.8, -4.0], "target": [0.0, 0.7, 0.0]}
GROUND = {"kind": "primitive", "primitive": "plane", "name": "start_ground", "position": [0.0, 0.0, 0.0]}
MESHES = [{"kind": "primitive", "primitive": "cube", "name": "start_cube", "position": [-1.0, 0.8, 0.0], "scale": [1.5, 1.5, 1.5]},
          {"kind": "primitive", "primitive": "sphere", "name": "start_sphere", "position": [1.0, 0.8, 0.0], "scale": [1.5, 1.5, 1.5]}]
# A pixel differs when a channel moves by more than this (0-255); the meshes cover at least this share of the view.
DIFFERENCE_THRESHOLD = 16
SMALLEST_COVERAGE = 0.05


class Report:
    """The lines of report.txt, printed as they come, and whether a check failed."""

    def __init__(self):
        self.lines = []
        self.has_failed = False

    def note(self, text: str) -> None:
        print(text, flush=True)
        self.lines.append(text)

    def check(self, is_passed: bool, text: str) -> None:
        self.has_failed |= not is_passed
        self.note("%s  %s" % ("pass" if is_passed else "FAIL", text))


def read_tool(command: list) -> str:
    """What a program of the system prints; its errors when it fails."""
    try:
        result = subprocess.run(command, capture_output=True, text=True, timeout=TOOL_TIMEOUT_SECONDS, check=False)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise vc.VisualTestError("%s did not run: %s" % (command[0], error))
    if result.returncode != 0:
        raise vc.VisualTestError("%s failed: %s" % (command[0], (result.stderr or result.stdout).strip()))
    return result.stdout


def parse_libraries(otool_output: str) -> list:
    """The libraries a program loads, from `otool -L`: a line with the program, then "<path> (versions)" each."""
    return [line.strip().split(" (compatibility")[0] for line in otool_output.splitlines()[1:] if line.strip()]


def find_foreign_libraries(bin_dir: Path, libraries: list) -> list:
    """The libraries that are neither macOS's own nor in the runtime folder."""
    return [library for library in libraries
            if not library.startswith(SYSTEM_LIBRARY_FOLDERS)
            and not (library.startswith("@") and (bin_dir / Path(library).name).exists())]


def check_libraries(report: Report, bin_dir: Path) -> None:
    for program in PROGRAMS:
        foreign = find_foreign_libraries(bin_dir, parse_libraries(read_tool(["otool", "-L", str(bin_dir / program)])))
        report.check(not foreign, "%s loads only libraries every Mac has%s" % (program, ": " + ", ".join(foreign) if foreign else ""))


class StartWatch:
    """Follows the output of an editor that starts: ends the wait when its start failed, and tells now and then
    what it does."""

    def __init__(self, report: Report, output_file: Path):
        self.report = report
        self.output_file = output_file
        self.started = time.time()
        self.next_progress = self.started + PROGRESS_SECONDS

    def __call__(self) -> None:
        lines = self.output_file.read_text(encoding="utf-8", errors="replace").splitlines()
        if any(START_FAILURE_LEVEL in line for line in lines):
            for line in [line for line in lines if any(level in line for level in ERROR_LEVELS)][:MOST_ERROR_LINES]:
                self.report.note("      %s" % line[:500])
            raise vc.VisualTestError("the editor could not start")
        if time.time() >= self.next_progress and lines:
            self.next_progress += PROGRESS_SECONDS
            self.report.note("      starting for %.0f s, last: %s" % (time.time() - self.started, lines[-1][:200]))


def retry(editor: vc.Editor, timeout: float, action, on_wait=None):
    """The action's result. Runs it again while it fails and the editor lives, for up to timeout seconds: a tool
    answers with an error while the editor compiles shaders or builds pipelines. on_wait runs between the tries,
    and ends them by raising."""
    deadline = time.time() + timeout
    while True:
        try:
            return action()
        except vc.VisualTestError as error:
            if editor.process.poll() is not None:
                raise vc.VisualTestError("the editor ended with code %d" % editor.process.returncode)
            if time.time() > deadline:
                raise vc.VisualTestError("still failing after %d s: %s" % (timeout, error))
        if on_wait is not None:
            on_wait()
        time.sleep(RETRY_SECONDS)


def check_graphics(report: Report, graphics: dict, wanted_backend: str) -> None:
    backend = graphics.get("backend", "")
    if wanted_backend:
        report.check(backend == wanted_backend, "the editor renders with %s, wanted %s" % (backend, wanted_backend))
    else:
        report.check(backend not in ("", NO_BACKEND), "the editor renders with %s" % backend)
    for feature in graphics.get("unavailable", []):
        report.note("      does not run %s: %s" % (feature.get("feature"), feature.get("reason")))


def capture_view(editor: vc.Editor) -> vc.Image:
    return retry(editor, DRAW_TIMEOUT_SECONDS, lambda: editor.capture("viewport_capture_scene", {"settle_frames": SETTLE_FRAMES}))


def check_scene(report: Report, editor: vc.Editor, output: Path) -> None:
    """Draws the default scene preset with two meshes, then without them."""
    editor.close_scene_prompt()
    editor.call("scene_new_from_preset", {"preset": SCENE_PRESET, "force": True})
    editor.call("scene_create_batch", {"items": [GROUND]})
    meshes = [entry["id"] for entry in editor.call("scene_create_batch", {"items": MESHES})["created"]]
    editor.call("selection_set", {"entity_ids": []})
    editor.call("viewport_set_render_size", {"width": RENDER_SIZE[0], "height": RENDER_SIZE[1], "panel": "scene"})
    editor.call("viewport_set_camera", CAMERA)
    with_meshes = capture_view(editor)
    take_screen_picture(report, output)
    editor.call("scene_set_active_batch", {"items": [{"entity_id": mesh, "active": False} for mesh in meshes]})
    without_meshes = capture_view(editor)
    vc.write_png(output / "scene.png", vc.side_by_side([with_meshes, without_meshes]))
    coverage = vc.compare(with_meshes, without_meshes, DIFFERENCE_THRESHOLD).differing_fraction
    report.check(coverage >= SMALLEST_COVERAGE, "the meshes change %.1f%% of the Scene view, at least %.0f%%" % (
        100.0 * coverage, 100.0 * SMALLEST_COVERAGE))


def check_log(report: Report, editor: vc.Editor) -> None:
    errors = editor.call("logs_get_recent", {"min_level": "error", "max_count": 50}).get("entries", [])
    report.check(not errors, "the editor logged %d error(s)" % len(errors))
    for entry in errors:
        report.note("      %s" % str(entry.get("text", entry))[:500])


def take_screen_picture(report: Report, output: Path) -> None:
    """The whole screen with the editor's window. No check: macOS lets only permitted programs take it."""
    if not IS_MACOS:
        return
    try:
        read_tool(["screencapture", "-x", str(output / "screen.png")])
    except vc.VisualTestError as error:
        report.note("note  no picture of the screen: %s" % error)


def write_stacks(report: Report, editor: vc.Editor, output: Path) -> None:
    """Where the threads of an editor that still runs are, for one that does not answer."""
    if not IS_MACOS or editor.process is None or editor.process.poll() is not None:
        return
    try:
        read_tool(["sample", str(editor.process.pid), "3", "-file", str(output / "stacks.txt")])
    except vc.VisualTestError as error:
        report.note("note  no stacks of the editor: %s" % error)


def copy_logs(bin_dir: Path, output: Path, started: float) -> None:
    """The logs written since `started`: a crash log of an earlier run stays beside the editor."""
    for name in LOG_FILES:
        log = bin_dir / name
        if log.exists() and log.stat().st_mtime >= started:
            shutil.copy(log, output / name)


def check_editor(report: Report, editor: vc.Editor, output: Path, wanted_backend: str) -> None:
    started = time.time()
    watch = StartWatch(report, output / EDITOR_OUTPUT_FILE)
    editor.start(START_TIMEOUT_SECONDS, watch)
    # The server answers before the main thread, which still compiles.
    status = retry(editor, START_TIMEOUT_SECONDS - (time.time() - started), lambda: editor.call("editor_get_status"), watch)
    report.check(True, "the editor opened a new project after %.0f s" % (time.time() - started))
    check_graphics(report, status.get("graphics", {}), wanted_backend)
    check_scene(report, editor, output)
    check_log(report, editor)


def run(arguments) -> int:
    bin_dir = Path(arguments.bin).resolve() if arguments.bin else vc.find_bin_dir(REPOSITORY, arguments.config)
    output = Path(arguments.output).resolve() if arguments.output else bin_dir / "test_results" / "visual" / "editor_start"
    if not (bin_dir / vc.EDITOR_EXECUTABLE).exists():
        raise vc.VisualTestError("no editor in %s; build it first" % bin_dir)
    vc.prepare_output(output, "editor_start.py")
    project = output / "project"
    project.mkdir()

    report = Report()
    if IS_MACOS:
        check_libraries(report, bin_dir)
    extra = ["--renderer", arguments.renderer] if arguments.renderer else []
    editor = vc.Editor(bin_dir, project, arguments.port, output / EDITOR_OUTPUT_FILE, extra)
    started = time.time()
    try:
        check_editor(report, editor, output, arguments.backend)
    except vc.VisualTestError as error:
        report.check(False, str(error))
        take_screen_picture(report, output)
        write_stacks(report, editor, output)
    finally:
        editor.stop()
        copy_logs(bin_dir, output, started)
    report.note("RESULT: %s" % ("FAIL" if report.has_failed else "pass"))
    (output / "report.txt").write_text("\n".join(report.lines) + "\n", encoding="ascii", errors="replace")
    print("pictures, logs and report: %s" % output)
    return 1 if report.has_failed else 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--config", default="RelWithDebInfo", help="the configured tree whose editor runs (build/<config>/bin)")
    parser.add_argument("--bin", default="", help="the runtime folder whose editor runs, in place of --config's")
    parser.add_argument("--backend", default="", help="the graphics API the editor must render with, e.g. Metal; default any")
    parser.add_argument("--renderer", default="", help="the editor's --renderer, e.g. vulkan or metal; default the editor's")
    parser.add_argument("--port", type=int, default=27421, help="the MCP port of the check's own editor; never another session's")
    parser.add_argument("--output", default="", help="where the project, pictures, logs and report go; default <bin>/test_results/visual/editor_start")
    arguments = parser.parse_args()
    started = time.time()
    try:
        code = run(arguments)
    except vc.VisualTestError as error:
        print("ERROR: %s" % error)
        code = 2
    print("took %.0f s" % (time.time() - started))
    return code


if __name__ == "__main__":
    sys.exit(main())
