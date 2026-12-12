"""Compatibility facade for the shared path rules used by AiDualOS."""
from pathlib import Path

from engine.cross_os import CrossOS


class DualPath:
    @staticmethod
    def current_os() -> str:
        return CrossOS.get_os()

    @staticmethod
    def get_workspace_root() -> Path:
        return CrossOS.get_workspace()

    @staticmethod
    def get_models_root() -> Path:
        return CrossOS.get_shared_drive() / "AI" / "Models"

    @staticmethod
    def get_storage_root() -> Path:
        return CrossOS.get_storage()

    @staticmethod
    def to_linux(path_str: str) -> str:
        path = path_str.replace("\\", "/")
        if path.lower().startswith("d:/"):
            root = str(CrossOS.get_linux_shared_drive()).replace("\\", "/").rstrip("/")
            return root + "/" + path[3:].lstrip("/")
        return path

    @staticmethod
    def to_windows(path_str: str) -> str:
        path = path_str.replace("\\", "/")
        shared = str(CrossOS.get_linux_shared_drive()).replace("\\", "/").rstrip("/")
        if path.casefold() == shared.casefold() or path.casefold().startswith(shared.casefold() + "/"):
            suffix = path[len(shared):].lstrip("/").replace("/", "\\")
            return "D:\\" + suffix
        return path_str

    @staticmethod
    def normalize(path_str: str) -> Path:
        return CrossOS.translate_path(path_str)
