import importlib.util
import json
import pathlib

_PATH = pathlib.Path(__file__).resolve().parents[2] / ".agents" / "hooks" / "guard_publish.py"
_spec = importlib.util.spec_from_file_location("guard_publish", _PATH)
gp = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(gp)


def decision_for(command):
    return gp.decide(json.dumps({"tool_name": "run_command", "tool_input": {"CommandLine": command}})).get("decision")


def test_plain_commands_are_allowed():
    for cmd in ["pio run -e metalio_eink4_plus_custom", "git status", "git commit -m 'x'", "git push-hook-test.sh"]:
        assert decision_for(cmd) is None, cmd


def test_publishing_asks_the_owner():
    for cmd in ["git push origin m4p-custom", "cd repo && git push", "git tag dcna-v0.2.0",
                "gh release create dcna-v1", "gh pr create", "git -C site push origin gh-pages"]:
        assert decision_for(cmd) == "ask", cmd


def test_history_destroying_commands_are_denied():
    for cmd in ["git push --force origin m4p-custom", "git push -f", "git reset --hard origin/m4p-custom",
                "git branch -D m4p-custom", "rm -rf ~/", "rm -rf /"]:
        assert decision_for(cmd) == "deny", cmd


def test_unknown_payload_shape_is_scanned_as_text():
    assert gp.decide('{"anything": {"cmd": "git push"}}').get("decision") == "ask"
    assert gp.decide("not json") == {}
