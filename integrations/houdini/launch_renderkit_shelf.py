"""Houdini 21.0 shelf button entrypoint for launching the RenderKit UI."""

from __future__ import annotations

import importlib
import logging
import os
import shutil
import subprocess
import sys
from collections.abc import Mapping
from pathlib import Path
from typing import Any, Optional

logger = logging.getLogger(__name__)

_ROP_OUTPUT_PARMS = (
    "vm_picture",
    "picture",
    "lopoutput",
    "sopoutput",
    "outputimage",
)


def _get_hou() -> Any:
    """Import Houdini's ``hou`` module optionally when running inside Houdini."""
    try:
        return importlib.import_module("hou")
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


def _eval_parm(node: Any, parm_name: str) -> Any:
    if node is None:
        return None
    parm_fn = getattr(node, "parm", None)
    if not callable(parm_fn):
        return None
    parm = parm_fn(parm_name)
    if parm is None:
        return None
    eval_fn = getattr(parm, "eval", None)
    if callable(eval_fn):
        return eval_fn()
    eval_str_fn = getattr(parm, "evalAsString", None)
    if callable(eval_str_fn):
        return eval_str_fn()
    return None


def _extract_rop_context(
    node: Any = None,
    env: Optional[Mapping[str, str]] = None,
) -> dict[str, Any]:
    try:
        houdini_mod = importlib.import_module("renderkit.integrations.houdini")
        return dict(houdini_mod.extract_houdini_rop_context(node, env=env))
    except ImportError:
        pass

    hou = _get_hou()
    env_map = os.environ if env is None else env
    if node is None and hou is not None and hasattr(hou, "pwd"):
        node = hou.pwd()

    output_pattern: Optional[str] = None
    for parm_name in _ROP_OUTPUT_PARMS:
        value = _eval_parm(node, parm_name)
        if isinstance(value, str) and value.strip():
            output_pattern = value.strip()
            break

    ocio_raw = env_map.get("OCIO", "")
    ocio_config_path = ocio_raw.strip() or None
    return {
        "output_pattern": output_pattern,
        "ocio_config_path": ocio_config_path,
    }


def _resolve_target_node(node: Any = None) -> Any:
    """Return ``node`` if given, otherwise the first selected Houdini node or ``hou.pwd()``."""
    if node is not None:
        return node

    hou = _get_hou()
    if hou is None:
        return None

    selected_fn = getattr(hou, "selectedNodes", None)
    if callable(selected_fn):
        selected = selected_fn()
        if selected:
            return selected[0]

    pwd_fn = getattr(hou, "pwd", None)
    if callable(pwd_fn):
        return pwd_fn()

    return None


def build_renderkit_ui_command(
    output_pattern: str | Path,
    *,
    layer: Optional[str] = None,
    preset: Optional[str | Path] = None,
    ocio_config_path: Optional[str] = None,
    executable: Optional[str] = None,
    env: Optional[Mapping[str, str]] = None,
) -> list[str]:
    """Build a command list to launch the RenderKit UI for a Houdini output sequence."""
    prefix = resolve_renderkit_command_prefix(executable=executable, env=env)
    is_python_cli = len(prefix) > 1
    cmd = [
        *prefix,
        "ui",
        "--open",
        str(output_pattern),
    ]
    if is_python_cli and layer:
        cmd.extend(["--layer", layer])
    if preset is not None:
        cmd.extend(["--preset", str(preset)])
    if is_python_cli and ocio_config_path:
        cmd.extend(["--ocio", ocio_config_path])
    return cmd


def launch_selected_node_in_renderkit(
    node: Any = None,
    *,
    preset: Optional[str | Path] = None,
    layer: Optional[str] = None,
    executable: Optional[str] = None,
) -> Optional[subprocess.Popen[Any]]:
    """Launch the RenderKit UI pre-populated with a Houdini node's render sequence.

    Args:
        node: Optional Houdini node. When ``None``, inspects ``hou.selectedNodes()``
            and falls back to ``hou.pwd()``.
        preset: Optional RenderKit preset name or JSON preset path.
        layer: Optional EXR layer/AOV name to pre-select in the UI.
        executable: Optional explicit RenderKit executable path override.

    Returns:
        Started :class:`subprocess.Popen` handle, or ``None`` if no output sequence
        pattern could be resolved from the node.
    """
    target_node = _resolve_target_node(node)
    context = _extract_rop_context(target_node)
    output_pattern = context.get("output_pattern")
    if not output_pattern:
        logger.warning(
            "RenderKit shelf launcher skipped: selected node has no output sequence parameter."
        )
        return None

    ocio_config_path = context.get("ocio_config_path")
    cmd = build_renderkit_ui_command(
        output_pattern,
        layer=layer,
        preset=preset,
        ocio_config_path=ocio_config_path,
        executable=executable,
    )
    if ocio_config_path:
        launch_env = os.environ.copy()
        launch_env["OCIO"] = str(ocio_config_path)
        return subprocess.Popen(cmd, env=launch_env)
    return subprocess.Popen(cmd)


if __name__ == "__main__":
    launch_selected_node_in_renderkit()
