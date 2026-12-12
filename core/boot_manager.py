"""
BootManager: Handles DualOS switching and the One-Shot Armed Token handshake.

Scenario 1:
  User requests task that needs another OS (or automated boot).
  System arms intent -> reboots.
  Target OS boots -> hook consumes intent (sets armed=false) -> executes task.

Scenario 2:
  User manually boots or reboots computer.
  Target OS boots -> hook inspects intent -> armed is false -> does NOTHING.
"""
import json
import logging
import subprocess
import sys
import time
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, Optional

from core.paths import DualPath

logger = logging.getLogger("aidualos.boot_manager")


class BootManager:
    def __init__(self):
        self.storage_dir = DualPath.get_storage_root()
        self.intent_file = self.storage_dir / "boot_intent.json"
        self.history_file = self.storage_dir / "boot_history.jsonl"
        self.config_file = self.storage_dir / "boot_config.json"
        self._ensure_default_config()

    def _ensure_default_config(self):
        """Ensures default EFI / bootloader configuration exists."""
        if not self.config_file.exists():
            default_config = {
                "windows": {
                    "reboot_cmd": ["shutdown", "/r", "/t", "3"],
                    "efi_bootsequence_guid": "",  # Optional GUID of EndeavourOS in Windows BCD
                },
                "linux": {
                    "reboot_cmd": ["sudo", "reboot"],
                    "grub_reboot_entry": "Windows Boot Manager",  # Or efibootmgr number
                    "use_efibootmgr": False,
                    "efi_boot_num": "0000"
                }
            }
            self.config_file.write_text(json.dumps(default_config, indent=2, ensure_ascii=False), encoding="utf-8")

    def get_config(self) -> Dict[str, Any]:
        try:
            return json.loads(self.config_file.read_text(encoding="utf-8"))
        except Exception:
            return {}

    def save_config(self, config: Dict[str, Any]):
        self.config_file.write_text(json.dumps(config, indent=2, ensure_ascii=False), encoding="utf-8")

    def arm_intent(
        self,
        target_os: str,
        task_name: Optional[str] = None,
        task_args: Optional[Dict[str, Any]] = None,
        auto_start_models: bool = False,
        ttl_seconds: int = 900
    ) -> Dict[str, Any]:
        """
        Arms a one-shot boot intent token.
        When target_os boots, it consumes this token and executes the requested task.
        """
        now = time.time()
        intent = {
            "armed": True,
            "target_os": target_os.lower(),
            "source_os": DualPath.current_os(),
            "created_at_epoch": now,
            "created_at_iso": datetime.now(timezone.utc).isoformat(),
            "ttl_seconds": ttl_seconds,
            "expires_at_epoch": now + ttl_seconds,
            "task_name": task_name,
            "task_args": task_args or {},
            "auto_start_models": auto_start_models
        }
        self.intent_file.write_text(json.dumps(intent, indent=2, ensure_ascii=False), encoding="utf-8")
        logger.info(f"Armed boot intent for {target_os}: task={task_name}")
        return intent

    def check_and_consume_intent(self) -> Optional[Dict[str, Any]]:
        """
        Called upon OS startup.
        Inspects boot_intent.json:
        - If armed == True and target_os matches current OS and not expired:
            Disarms token (sets armed=False) and returns task data (Scenario 1).
        - If armed == False or expired or target_os mismatch:
            Returns None (Scenario 2: manual boot, do nothing).
        """
        if not self.intent_file.exists():
            return None

        try:
            intent = json.loads(self.intent_file.read_text(encoding="utf-8"))
        except Exception as e:
            logger.error(f"Failed to read boot intent: {e}")
            return None

        now = time.time()
        is_armed = intent.get("armed", False)
        target_os = intent.get("target_os", "")
        expires_at = intent.get("expires_at_epoch", 0)
        current_os = DualPath.current_os()

        # Always disarm on boot check to prevent loops
        disarmed_intent = dict(intent)
        disarmed_intent["armed"] = False
        disarmed_intent["consumed_at_epoch"] = now
        disarmed_intent["consumed_at_iso"] = datetime.now(timezone.utc).isoformat()
        disarmed_intent["consumed_by_os"] = current_os

        try:
            self.intent_file.write_text(json.dumps(disarmed_intent, indent=2, ensure_ascii=False), encoding="utf-8")
            # Append to history
            with open(self.history_file, "a", encoding="utf-8") as hf:
                hf.write(json.dumps(disarmed_intent, ensure_ascii=False) + "\n")
        except Exception as e:
            logger.warning(f"Could not update boot intent file: {e}")

        # Check conditions
        if not is_armed:
            logger.info("Boot check: Intent was not armed (Scenario 2: Manual boot, idle).")
            return None

        if target_os != current_os:
            logger.warning(f"Boot check: Intent was armed for '{target_os}', but booted into '{current_os}'. Ignoring.")
            return None

        if now > expires_at:
            logger.warning(f"Boot check: Armed intent has expired ({now - expires_at:.1f}s ago). Ignoring.")
            return None

        logger.info(f"Boot check: Armed intent verified! Executing task: {intent.get('task_name')} (Scenario 1).")
        return intent

    def switch_os(
        self,
        target_os: str,
        task_name: Optional[str] = None,
        task_args: Optional[Dict[str, Any]] = None,
        auto_start_models: bool = False,
        reboot_now: bool = True
    ) -> bool:
        """
        Arms intent and initiates reboot into target_os.
        """
        target = target_os.lower()
        current = DualPath.current_os()

        if target == current:
            logger.warning(f"Already running in {current}. No switch needed.")
            return False

        # 1. Arm intent
        self.arm_intent(
            target_os=target,
            task_name=task_name,
            task_args=task_args,
            auto_start_models=auto_start_models
        )

        cfg = self.get_config()

        # 2. Configure next bootloader entry if needed
        if current == "windows" and target == "linux":
            guid = cfg.get("windows", {}).get("efi_bootsequence_guid", "")
            if guid:
                try:
                    subprocess.run(["bcdedit", "/set", "{fwbootmgr}", "bootsequence", guid], check=False)
                except Exception as e:
                    logger.warning(f"Could not set bcdedit bootsequence: {e}")

        elif current == "linux" and target == "windows":
            if cfg.get("linux", {}).get("use_efibootmgr", False):
                boot_num = cfg.get("linux", {}).get("efi_boot_num", "0000")
                try:
                    subprocess.run(["sudo", "efibootmgr", "-n", boot_num], check=False)
                except Exception as e:
                    logger.warning(f"Could not set efibootmgr: {e}")
            else:
                grub_entry = cfg.get("linux", {}).get("grub_reboot_entry", "Windows Boot Manager")
                try:
                    subprocess.run(["sudo", "grub-reboot", grub_entry], check=False)
                except Exception as e:
                    logger.warning(f"Could not set grub-reboot: {e}")

        # 3. Reboot
        if reboot_now:
            reboot_cmd = cfg.get(current, {}).get("reboot_cmd")
            if not reboot_cmd:
                reboot_cmd = ["shutdown", "/r", "/t", "3"] if current == "windows" else ["sudo", "reboot"]
            logger.info(f"Initiating reboot via: {' '.join(reboot_cmd)}")
            subprocess.run(reboot_cmd, check=False)

        return True
