"""Run with python3 test/test_home_focus.py after building simulator_x4_pro."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SIMULATOR = ROOT / ".pio/build/simulator_x4_pro/program"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--simulator", type=Path, default=DEFAULT_SIMULATOR,
                        help="Path to the simulator executable (default: %(default)s)")
    simulator = parser.parse_args().simulator.resolve()

    for theme, settings_tap in [(4, "0.92,0.94"), (1, "0.40,0.70")]:  # Cover Grid, Lyra
        run_case(simulator, theme, settings_tap)
    print("Home focus regression checks passed")


def run_case(simulator, theme, settings_tap):
    # Each WAIT restarts the script clock after the destination has rendered.
    home = "WAIT:SCREEN: .*Alpha"
    settings = "WAIT:SCREEN: .*Settings .*System .*Display"
    back = "TAP:0.06,0.08,100"
    script = (
        f"0:{home};150:SHOT:start.bmp;"
        # Swipe down from the first book to wrap the cursor to Settings.
        "300:SWIPE:0.5,0.3,0.5,0.65,250;850:SHOT:focused.bmp;"
        f"1000:TAP:{settings_tap},100;1200:{settings};150:SHOT:settings.bmp;"
        "300:TAP:0.40,0.25,100;500:WAIT:SCREEN: .*Display .*Sleep Screen;"
        f"150:{back};350:{settings};150:SHOT:returned.bmp;"
        f"300:{back};500:{home};150:SHOT:touch.bmp;"
        # Confirm must still open Settings even though the cursor is hidden.
        f"300:ENTER;500:{settings};150:{back};350:{home};150:SHOT:button.bmp;"
        "300:DOWN;800:SHOT:book.bmp;950:QUIT"
    )
    with tempfile.TemporaryDirectory() as directory:
        root = Path(directory)
        sd = root / "sd"
        cache = sd / ".crosspoint"
        cache.mkdir(parents=True)
        (sd / "Alpha.txt").write_text("Alpha\n")
        book = {"path": "/Alpha.txt", "title": "Alpha", "author": "", "coverBmpPath": ""}
        (cache / "recent.json").write_text(json.dumps({"books": [book]}))
        (cache / "settings.json").write_text(json.dumps({"uiTheme": theme, "orientation": 0}))
        (cache / "state.json").write_text(json.dumps({"openEpubPath": "", "showBootScreen": False}))
        env = dict(os.environ, SDL_VIDEODRIVER="dummy", CROSSPOINT_SIM_SD=str(sd),
                   CROSSPOINT_SIM_SCREEN_TEXT="1", CROSSPOINT_SIM_INPUT_SCRIPT=script,
                   CROSSPOINT_SIM_WAIT_TIMEOUT_MS="3000")
        result = subprocess.run([simulator], cwd=root, env=env, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=30)
        assert result.returncode == 0, result.stdout.decode(errors="replace")[-2000:]

        # Compare frames from the same run so no reference images are needed.
        def frame(name):
            return (root / f"{name}.bmp").read_bytes()

        assert frame("start") != frame("focused"), "Swipe failed to show the Home cursor"
        assert frame("start") == frame("touch"), f"Theme {theme}: tapping Settings left a highlight on Home"
        assert frame("focused") == frame("button"), "Confirm failed to restore the Settings highlight"
        assert frame("settings") == frame("returned"), "Returning from Display changed the list viewport or focus"
        assert frame("start") != frame("book"), f"Theme {theme}: button focus missing on the book"


if __name__ == "__main__":
    main()
