"""Foundry Nuke ``menu.py`` integration helper for RenderKit dailies and UI."""

from __future__ import annotations

import importlib
import json
import logging
import os
import re
import shutil
import subprocess
import sys
from collections.abc import Mapping
from pathlib import Path
from typing import Any, Optional

logger = logging.getLogger(__name__)


def _get_nuke() -> Any:
    """Import Foundry Nuke's ``nuke`` module optionally."""
    try:
        return importlib.import_module("nuke")
    except ImportError:
        return None


def resolve_renderkit_command_prefix(
    executable: Optional[str] = None,
    env: Optional[Mapping[str, str]] = None,
) -> list[str]:
    """Resolve the RenderKit executable or Python CLI fallback command prefix.

    Resolution order:
    1. Explicit ``executable`` if provided.
    2. ``$RENDERKIT_EXECUTABLE`` environment variable.
    3. ``RenderKit`` or ``renderkit`` native executable discovered on ``PATH``.
    4. Fallback to ``[sys.executable, "-m", "renderkit.cli.main"]``.
    """
    if executable is not None and str(executable).strip():
        return [str(executable).strip()]

    env_map = os.environ if env is None else env
    env_executable = env_map.get("RENDERKIT_EXECUTABLE", "").strip()
    if env_executable:
        return [env_executable]

    path_override = env_map["PATH"] if env is not None and "PATH" in env_map else None
    for binary_name in ("RenderKit", "renderkit"):
        resolved = (
            shutil.which(binary_name, path=path_override)
            if path_override is not None
            else shutil.which(binary_name)
        )
        if resolved:
            return [resolved]

    return [sys.executable, "-m", "renderkit.cli.main"]


def _get_knob(node: Any, knob_name: str) -> Any:
    if node is None:
        return None
    knob_fn = getattr(node, "knob", None)
    if callable(knob_fn):
        knob = knob_fn(knob_name)
        if knob is not None:
            return knob
    try:
        return node[knob_name]
    except (KeyError, IndexError, TypeError):
        return None


def _read_knob_value(node: Any, knob_name: str, *, prefer_evaluate: bool = False) -> Any:
    knob = _get_knob(node, knob_name)
    if knob is None:
        return None
    if prefer_evaluate:
        evaluate_fn = getattr(knob, "evaluate", None)
        if callable(evaluate_fn):
            evaluated = evaluate_fn()
            if evaluated is not None and str(evaluated).strip():
                return evaluated
    value_fn = getattr(knob, "value", None)
    if callable(value_fn):
        return value_fn()
    return None


def _coerce_int(value: Any) -> Optional[int]:
    if value is None or isinstance(value, bool):
        return None
    try:
        return int(round(float(value)))
    except (TypeError, ValueError):
        return None


def _extract_nuke_node_context(
    node: Any,
    env: Optional[Mapping[str, str]] = None,
) -> dict[str, Any]:
    try:
        nuke_mod = importlib.import_module("renderkit.integrations.nuke")
        return dict(nuke_mod.extract_nuke_node_context(node, env=env))
    except ImportError:
        pass

    env_map = os.environ if env is None else env
    raw_file = _read_knob_value(node, "file", prefer_evaluate=True)
    output_pattern = (
        str(raw_file).strip() if raw_file is not None and str(raw_file).strip() else None
    )

    first_frame = _coerce_int(_read_knob_value(node, "first"))
    if first_frame is None and callable(getattr(node, "firstFrame", None)):
        first_frame = _coerce_int(node.firstFrame())

    last_frame = _coerce_int(_read_knob_value(node, "last"))
    if last_frame is None and callable(getattr(node, "lastFrame", None)):
        last_frame = _coerce_int(node.lastFrame())

    raw_colorspace = _read_knob_value(node, "colorspace", prefer_evaluate=True)
    colorspace = (
        str(raw_colorspace).strip()
        if raw_colorspace is not None and str(raw_colorspace).strip()
        else None
    )

    ocio_raw = env_map.get("OCIO", "")
    ocio_config_path = ocio_raw.strip() or None

    return {
        "output_pattern": output_pattern,
        "first_frame": first_frame,
        "last_frame": last_frame,
        "colorspace": colorspace,
        "ocio_config_path": ocio_config_path,
    }


def _resolve_preset_codec(
    preset: Optional[str | Path],
    env: Optional[Mapping[str, str]] = None,
) -> Optional[str]:
    if preset is None:
        return None

    env_map = os.environ if env is None else env
    preset_str = str(preset).strip()
    if not preset_str:
        return None

    candidate_paths: list[Path] = [Path(preset_str)]
    search_roots = [
        p.strip()
        for p in env_map.get("RENDERKIT_PRESET_PATH", "").split(os.pathsep)
        if p.strip()
    ]
    repo_presets = Path(__file__).resolve().parent.parent.parent / "presets"
    search_roots.append(str(repo_presets))

    for root in search_roots:
        root_path = Path(root)
        candidate_paths.append(root_path / preset_str)
        if not preset_str.endswith(".json"):
            candidate_paths.append(root_path / f"{preset_str}.json")

    for candidate in candidate_paths:
        if candidate.is_file():
            try:
                data = json.loads(candidate.read_text(encoding="utf-8"))
                codec = data.get("codec")
                if isinstance(codec, str) and codec.strip():
                    return codec.strip()
            except (OSError, ValueError):
                pass
    return None


def _default_output_video_path(output_pattern: str | Path, container_ext: str) -> Path:
    pattern_path = Path(output_pattern)
    stem = pattern_path.stem
    cleaned = re.sub(r"(?:[._-])?(?:%0?\d*d|\$F\d*|#+|\d{3,5})$", "", stem)
    base_name = cleaned or stem or "render"
    return pattern_path.parent / f"{base_name}{container_ext}"


def _container_extension_for_codec(codec: str) -> str:
    if codec.strip().lower().startswith(("prores", "dnxhd", "dnxhr")):
        return ".mov"
    return ".mp4"


def _get_selected_node(node: Any = None) -> Any:
    """Return ``node`` if provided, or the active selected node in Nuke."""
    if node is not None:
        return node

    nuke = _get_nuke()
    if nuke is None:
        return None

    selected_fn = getattr(nuke, "selectedNode", None)
    if callable(selected_fn):
        try:
            return selected_fn()
        except ValueError:
            pass

    selected_nodes_fn = getattr(nuke, "selectedNodes", None)
    if callable(selected_nodes_fn):
        nodes = selected_nodes_fn()
        if nodes:
            return nodes[0]

    return None


def build_nuke_ui_command(
    node: Any,
    *,
    preset: Optional[str | Path] = None,
    executable: Optional[str] = None,
    env: Optional[Mapping[str, str]] = None,
) -> list[str]:
    """Build a command list to launch the RenderKit UI for a Nuke node's sequence."""
    context = _extract_nuke_node_context(node, env=env)
    output_pattern = context.get("output_pattern")
    if not output_pattern:
        raise ValueError("Nuke node does not have a valid 'file' knob value.")

    prefix = resolve_renderkit_command_prefix(executable=executable, env=env)
    is_python_cli = len(prefix) > 1
    cmd = [
        *prefix,
        "ui",
        "--open",
        str(output_pattern),
    ]
    if preset is not None:
        cmd.extend(["--preset", str(preset)])
    if is_python_cli and context.get("ocio_config_path"):
        cmd.extend(["--ocio", context["ocio_config_path"]])
    return cmd


def generate_dailies_for_selected_node(
    node: Any = None,
    *,
    preset: Optional[str | Path] = None,
    codec: str = "prores_422",
    executable: Optional[str] = None,
) -> Optional[Path]:
    """Convert the selected Nuke Write/Read node's sequence to a dailies movie.

    Args:
        node: Optional Nuke node. Defaults to the currently selected node in Nuke.
        preset: Optional RenderKit preset name or JSON preset path.
        codec: Target video codec (defaults to ``'prores_422'`` unless overridden by preset).
        executable: Optional explicit RenderKit executable path override.

    Returns:
        Path to the generated dailies movie, or ``None`` if no node is selected.
    """
    target_node = _get_selected_node(node)
    if target_node is None:
        logger.warning("RenderKit: no Nuke node selected for dailies generation.")
        return None

    context = _extract_nuke_node_context(target_node)
    output_pattern = context.get("output_pattern")
    if not output_pattern:
        logger.warning("RenderKit: selected Nuke node does not have a valid 'file' knob value.")
        return None

    preset_codec = _resolve_preset_codec(preset)
    effective_codec = preset_codec if preset_codec is not None and codec == "prores_422" else codec
    resolved_output = _default_output_video_path(
        output_pattern, _container_extension_for_codec(effective_codec)
    )

    cmd = [
        *resolve_renderkit_command_prefix(executable=executable),
        "convert-exr-sequence",
        str(output_pattern),
        str(resolved_output),
        "--overwrite",
    ]
    if preset is not None:
        cmd.extend(["--preset", str(preset)])
    if preset is None or codec != "prores_422":
        cmd.extend(["--codec", effective_codec])
    if context.get("first_frame") is not None:
        cmd.extend(["--start-frame", str(context["first_frame"])])
    if context.get("last_frame") is not None:
        cmd.extend(["--end-frame", str(context["last_frame"])])
    if context.get("ocio_config_path"):
        cmd.extend(["--ocio", context["ocio_config_path"]])
    colorspace = context.get("colorspace")
    if colorspace and colorspace.lower() != "default":
        cmd.extend(["--input-space", colorspace])

    subprocess.run(cmd, check=True)
    return resolved_output


def open_selected_node_in_renderkit_ui(
    node: Any = None,
    *,
    preset: Optional[str | Path] = None,
    executable: Optional[str] = None,
) -> Optional[subprocess.Popen[Any]]:
    """Launch the RenderKit desktop UI for the selected Nuke Write/Read node.

    Args:
        node: Optional Nuke node. Defaults to the currently selected node in Nuke.
        preset: Optional RenderKit preset name or JSON preset path.
        executable: Optional explicit RenderKit executable path override.

    Returns:
        Started :class:`subprocess.Popen` handle, or ``None`` if no node is selected.
    """
    target_node = _get_selected_node(node)
    if target_node is None:
        logger.warning("RenderKit: no Nuke node selected to open in RenderKit UI.")
        return None

    context = _extract_nuke_node_context(target_node)
    cmd = build_nuke_ui_command(target_node, preset=preset, executable=executable)
    ocio_config_path = context.get("ocio_config_path")
    if ocio_config_path:
        launch_env = os.environ.copy()
        launch_env["OCIO"] = str(ocio_config_path)
        return subprocess.Popen(cmd, env=launch_env)
    return subprocess.Popen(cmd)


def create_dailies_menu(menu: Any = None) -> Any:
    """Register RenderKit dailies actions on a Nuke menu.

    Args:
        menu: Optional Nuke menu object. When ``None``, resolves ``nuke.menu("Nuke")``
            and creates/retrieves a ``"RenderKit"`` submenu.

    Returns:
        The menu object that received the commands, or ``None`` when running outside Nuke.
    """
    target_menu = menu
    if target_menu is None:
        nuke = _get_nuke()
        if nuke is None:
            return None
        menubar = nuke.menu("Nuke")
        if menubar is None:
            return None
        target_menu = menubar.addMenu("RenderKit") if hasattr(menubar, "addMenu") else menubar
    elif not hasattr(target_menu, "addCommand") and hasattr(target_menu, "addMenu"):
        target_menu = target_menu.addMenu("RenderKit")

    target_menu.addCommand(
        "Generate Dailies (RenderKit)",
        generate_dailies_for_selected_node,
    )
    target_menu.addCommand(
        "Open in RenderKit UI",
        open_selected_node_in_renderkit_ui,
    )
    return target_menu


if _get_nuke() is not None:
    create_dailies_menu()
