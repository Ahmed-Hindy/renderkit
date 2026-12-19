"""Houdini 21.0 ROP / Solaris Husk / TOPs post-render dailies wrapper script."""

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

_ROP_OUTPUT_PARMS = (
    "vm_picture",
    "picture",
    "lopoutput",
    "sopoutput",
    "outputimage",
)
_DEFAULT_HOUDINI_FPS = 24.0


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

    fps = _DEFAULT_HOUDINI_FPS
    if hou is not None and hasattr(hou, "fps"):
        try:
            hou_fps = float(hou.fps())
            if hou_fps > 0:
                fps = hou_fps
        except (TypeError, ValueError):
            pass

    ocio_raw = env_map.get("OCIO", "")
    ocio_config_path = ocio_raw.strip() or None
    return {
        "output_pattern": output_pattern,
        "fps": fps,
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


def _container_extension_for_codec(codec: Optional[str], preset: Optional[str | Path]) -> str:
    effective = (codec or "").strip().lower()
    if not effective and preset is not None:
        preset_name = Path(str(preset)).stem.lower()
        if "prores" in preset_name or "dnxhd" in preset_name:
            return ".mov"
    if (codec or "").strip().lower().startswith(("prores", "dnxhd", "dnxhr")):
        return ".mov"
    return ".mp4"


def build_post_render_command(
    output_pattern: str | Path,
    output_video: str | Path,
    *,
    preset: Optional[str | Path] = None,
    fps: Optional[float] = None,
    ocio_config_path: Optional[str] = None,
    contact_sheet: bool = False,
    executable: Optional[str] = None,
    env: Optional[Mapping[str, str]] = None,
) -> list[str]:
    """Build a RenderKit CLI command to convert a Houdini render sequence to dailies."""
    cmd = [
        *resolve_renderkit_command_prefix(executable=executable, env=env),
        "convert-exr-sequence",
        str(output_pattern),
        str(output_video),
        "--overwrite",
    ]
    if preset is not None:
        cmd.extend(["--preset", str(preset)])
    if fps is not None:
        cmd.extend(["--fps", str(fps)])
    if ocio_config_path:
        cmd.extend(["--ocio", ocio_config_path])
    if contact_sheet:
        cmd.append("--contact-sheet")
    return cmd


def main(
    node: Any = None,
    *,
    preset: Optional[str | Path] = None,
    contact_sheet: bool = False,
    executable: Optional[str] = None,
) -> Optional[Path]:
    """Generate a RenderKit review movie from a Houdini ROP/LOP/TOP node after rendering.

    Suitable for Houdini 21.0 ROP Post-Render Scripts, Solaris Husk USD Render ROPs,
    and TOPs/PDG post-render callbacks. Falls back gracefully when run outside ``hou``.

    Args:
        node: Optional Houdini node instance. Defaults to ``hou.pwd()`` inside Houdini.
        preset: Optional RenderKit preset name (resolved via ``RENDERKIT_PRESET_PATH``)
            or path to a JSON preset file.
        contact_sheet: Whether to enable multi-AOV contact sheet mode.
        executable: Optional explicit RenderKit executable path override.

    Returns:
        Path to the generated video file, or ``None`` if no output sequence pattern
        could be resolved from the node.
    """
    hou = _get_hou()
    target_node = node
    if target_node is None and hou is not None and hasattr(hou, "pwd"):
        target_node = hou.pwd()

    context = _extract_rop_context(target_node)
    output_pattern = context.get("output_pattern")
    if not output_pattern:
        logger.warning(
            "RenderKit post-render skipped: could not resolve an output sequence pattern."
        )
        return None

    preset_codec = _resolve_preset_codec(preset)
    container_ext = _container_extension_for_codec(preset_codec, preset)
    resolved_output = _default_output_video_path(output_pattern, container_ext)
    fps = context.get("fps") if hou is not None and preset is None else None

    cmd = build_post_render_command(
        output_pattern,
        resolved_output,
        preset=preset,
        fps=fps,
        ocio_config_path=context.get("ocio_config_path"),
        contact_sheet=contact_sheet,
        executable=executable,
    )
    subprocess.run(cmd, check=True)
    return resolved_output


if __name__ == "__main__":
    main()
