"""manifest.json must agree with every worker's argparse parser; nothing private may be named."""

import argparse
import importlib
import json
import os
import re

import pytest

WORKERS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
with open(os.path.join(WORKERS, "manifest.json"), encoding="utf-8") as handle:
    MANIFEST = json.load(handle)
KINDS = {"file-in", "file-out", "dir", "int", "float", "text", "choice", "flag"}
ENVS = {"vision", "gen", "none"}


def parser_for(entry):
    module = importlib.import_module(entry["script"][: -len(".py")])
    return module.build_parser()


def real_actions(parser):
    return [a for a in parser._actions if not isinstance(a, argparse._HelpAction)]


def param_name(action):
    if not action.option_strings:
        return action.dest
    return max(action.option_strings, key=len).lstrip("-")


def test_manifest_is_a_list_of_unique_workers():
    names = [w["name"] for w in MANIFEST]
    assert len(names) == len(set(names))
    assert {"matte", "matte-fine", "matte-diff", "pose", "hands", "look", "remake", "flf2v", "inpaint", "stock", "dropbox"} <= set(names)


@pytest.mark.parametrize("entry", MANIFEST, ids=lambda e: e["name"])
def test_entry_fields(entry):
    assert set(entry) == {"name", "group", "summary", "script", "env", "gpu", "mem_cap", "params"}
    assert os.path.isfile(os.path.join(WORKERS, entry["script"]))
    assert entry["env"] in ENVS
    assert isinstance(entry["gpu"], bool)
    assert re.fullmatch(r"\d+[MG]", entry["mem_cap"])
    assert entry["summary"] and "\n" not in entry["summary"]


@pytest.mark.parametrize("entry", MANIFEST, ids=lambda e: e["name"])
def test_params_match_argparse(entry):
    actions = real_actions(parser_for(entry))
    by_name = {param_name(a): a for a in actions}
    listed = [p["name"] for p in entry["params"]]
    assert listed == [param_name(a) for a in actions], "params must list every argument, in parser order"
    assert len(set(listed)) == len(listed)
    for p in entry["params"]:
        action = by_name[p["name"]]
        assert set(p) == {"name", "kind", "positional", "required", "default", "choices", "help"}
        assert p["kind"] in KINDS
        assert p["positional"] == (not action.option_strings)
        if p["positional"]:
            assert p["required"] == (action.nargs not in ("?", "*"))
        else:
            assert p["required"] == bool(action.required)
        expected_default = False if isinstance(action, argparse._StoreTrueAction) else action.default
        if isinstance(expected_default, tuple):
            expected_default = list(expected_default)
        assert p["default"] == expected_default
        assert p["choices"] == (list(action.choices) if action.choices else [])
        assert p["help"] == (action.help or "")
        assert p["help"], f"{entry['name']} {p['name']} has no help text"


@pytest.mark.parametrize("entry", MANIFEST, ids=lambda e: e["name"])
def test_kinds_fit_the_argument_types(entry):
    by_name = {param_name(a): a for a in real_actions(parser_for(entry))}
    for p in entry["params"]:
        action = by_name[p["name"]]
        if p["kind"] == "flag":
            assert isinstance(action, argparse._StoreTrueAction)
        if p["kind"] == "choice":
            assert action.choices
        if p["kind"] in ("int", "float"):
            assert callable(action.type) and not action.choices
        if p["kind"] in ("file-in", "file-out", "dir"):
            assert action.type is None and not action.choices
        if p["kind"] == "text":
            assert action.type not in (int, float) and not action.choices


@pytest.mark.parametrize("entry", MANIFEST, ids=lambda e: e["name"])
def test_model_workers_have_check_and_force(entry):
    names = {p["name"] for p in entry["params"]}
    if entry["name"] not in ("dropbox", "stock", "look", "matte-diff"):
        assert "check" in names
    if entry["name"] != "dropbox":
        assert "force" in names
    if entry["gpu"]:
        assert "vram-fraction" in names


def test_vram_defaults_never_above_cap():
    for entry in MANIFEST:
        for p in entry["params"]:
            if p["name"] == "vram-fraction":
                assert 0 < p["default"] <= 0.8


def test_no_private_names_in_the_published_files():
    # nothing machine-specific: no absolute home path of a real account
    forbidden = re.compile(r"/home/(?!u\b|user\b)[a-z0-9_-]+", re.IGNORECASE)
    for root, _dirs, files in os.walk(WORKERS):
        if "__pycache__" in root:
            continue
        for name in files:
            if name.endswith((".py", ".json", ".md", ".txt")) and name != "test_manifest.py":
                with open(os.path.join(root, name), encoding="utf-8") as handle:
                    text = handle.read()
                assert not forbidden.search(text), f"private name in {name}"
