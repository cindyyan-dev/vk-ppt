#!/usr/bin/env python3
import argparse
import json
import os
import subprocess
import time

ROOT = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(ROOT, "out")
LAYER_NAME = "VK_LAYER_PPT_perdraw"
LAYER_SO = os.path.join(OUT, "android", "libVkLayer_ppt.so")
REMOTE_TMP = "/data/local/tmp/libVkLayer_ppt.so"
SETTINGS = ("enable_gpu_debug_layers", "gpu_debug_app", "gpu_debug_layers", "gpu_debug_layer_app")


def log(msg):
    print(time.strftime("%H:%M:%S ") + str(msg), flush=True)


def adb(serial, *a, check=True):
    args = [str(x) for x in a]
    if args[:1] == ["shell"]:
        args = [x if x else "''" for x in args]
    r = subprocess.run(["adb", "-s", serial] + args, capture_output=True)
    out = r.stdout.decode("utf-8", errors="replace")
    if check and r.returncode != 0:
        raise SystemExit("adb %s failed (%d): %s %s" % (" ".join(str(x) for x in a), r.returncode, out.strip(),
                                                         r.stderr.decode("utf-8", errors="replace").strip()))
    return out


def settings_path(serial):
    return os.path.join(OUT, "settings-%s.json" % serial)


def deploy(serial, package):
    if not os.path.exists(LAYER_SO):
        raise SystemExit("build the android target first: %s missing" % LAYER_SO)
    saved = settings_path(serial)
    if not os.path.exists(saved):
        original = {k: adb(serial, "shell", "settings", "get", "global", k).strip() for k in SETTINGS}
        if original["enable_gpu_debug_layers"] == "1" and original["gpu_debug_app"] not in ("null", "", package):
            raise SystemExit("another GPU debug session targets %s; undeploy it first" % original["gpu_debug_app"])
        os.makedirs(OUT, exist_ok=True)
        with open(saved, "w", encoding="utf-8") as f:
            json.dump(original, f, indent=2)
        log("saved original GPU debug settings to %s" % saved)
    adb(serial, "shell", "am", "force-stop", package)
    time.sleep(1.0)
    adb(serial, "push", LAYER_SO, REMOTE_TMP)
    out = adb(serial, "shell", "run-as", package, "cp", REMOTE_TMP, "./libVkLayer_ppt.so", check=False)
    if "run-as" in out or "not debuggable" in out:
        raise SystemExit("run-as failed for %s (is the package debuggable?): %s" % (package, out.strip()))
    adb(serial, "shell", "settings", "put", "global", "enable_gpu_debug_layers", "1")
    adb(serial, "shell", "settings", "put", "global", "gpu_debug_app", package)
    adb(serial, "shell", "settings", "put", "global", "gpu_debug_layers", LAYER_NAME)
    adb(serial, "shell", "settings", "delete", "global", "gpu_debug_layer_app")
    log("deployed %s for %s on %s" % (LAYER_NAME, package, serial))


def cmd_deploy(args):
    deploy(args.serial, args.package)
    if args.launch:
        launch(args.serial, args.package, args.activity)


def undeploy(serial, package):
    adb(serial, "shell", "am", "force-stop", package)
    saved = settings_path(serial)
    if os.path.exists(saved):
        with open(saved, encoding="utf-8") as f:
            original = json.load(f)
        for k, v in original.items():
            if v in ("null", ""):
                adb(serial, "shell", "settings", "delete", "global", k)
            else:
                adb(serial, "shell", "settings", "put", "global", k, v)
        os.remove(saved)
        log("restored GPU debug settings from %s" % saved)
    else:
        adb(serial, "shell", "settings", "put", "global", "enable_gpu_debug_layers", "0")
        for k in ("gpu_debug_app", "gpu_debug_layers", "gpu_debug_layer_app"):
            adb(serial, "shell", "settings", "delete", "global", k)
        log("no saved settings; GPU debug layers disabled")
    adb(serial, "shell", "run-as", package, "rm", "-f", "./libVkLayer_ppt.so", check=False)


def cmd_undeploy(args):
    undeploy(args.serial, args.package)


def launch(serial, package, activity):
    adb(serial, "shell", "input", "keyevent", "KEYCODE_WAKEUP")
    adb(serial, "shell", "wm", "dismiss-keyguard", check=False)
    adb(serial, "shell", "am", "force-stop", package)
    time.sleep(1.0)
    adb(serial, "logcat", "-c", check=False)
    adb(serial, "shell", "am", "start", "-n", "%s/%s" % (package, activity))
    log("launched %s/%s" % (package, activity))


def main():
    p = argparse.ArgumentParser(prog="ppt.py")
    sub = p.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("deploy", help="push the layer and point the GPU debug settings at it")
    s.add_argument("--serial", required=True)
    s.add_argument("--package", required=True)
    s.add_argument("--launch", action="store_true")
    s.add_argument("--activity", default="com.epicgames.unreal.GameActivity")
    s.set_defaults(fn=cmd_deploy)

    s = sub.add_parser("undeploy", help="restore the GPU debug settings saved by deploy")
    s.add_argument("--serial", required=True)
    s.add_argument("--package", required=True)
    s.set_defaults(fn=cmd_undeploy)

    args = p.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
