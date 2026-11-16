#!/usr/bin/env python3
import argparse
import json
import os
import re
import subprocess
import time

from analysis import report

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


def pull(serial, package, remote, local):
    if remote.startswith("/data/"):
        r = subprocess.run(["adb", "-s", serial, "exec-out", "run-as", package, "cat", remote], capture_output=True)
        if r.returncode != 0 or not r.stdout:
            raise SystemExit("cannot read %s through run-as %s" % (remote, package))
        with open(local, "wb") as f:
            f.write(r.stdout)
    else:
        adb(serial, "pull", remote, local)


def capture(serial, package, tag, timeout=60, outdir=None):
    outdir = outdir or os.path.join(OUT, "captures")
    os.makedirs(outdir, exist_ok=True)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    adb(serial, "shell", "log", "-t", "ppt", "-p", "i", "trigger " + stamp)
    adb(serial, "shell", "setprop", "debug.ppt.trigger", stamp)
    deadline = time.time() + timeout
    found = None
    while time.time() < deadline and not found:
        time.sleep(0.5)
        lines = adb(serial, "logcat", "-d", "-s", "ppt:I", check=False).splitlines()
        idx = -1
        for i, l in enumerate(lines):
            if "trigger " + stamp in l:
                idx = i
        if idx < 0:
            continue
        for l in lines[idx:]:
            m = re.search(r"frame (\d+): wrote \d+ draws to (\S+\.csv)", l)
            if m:
                found = m
    if not found:
        log("no capture within %ds for %s; last ppt log lines:" % (timeout, tag or package))
        for l in adb(serial, "logcat", "-d", "-s", "ppt", check=False).splitlines()[-12:]:
            log("  " + l)
        return None
    frame, remote = found.group(1), found.group(2)
    name = "%s-frame%s" % (tag, frame) if tag else "frame%s" % frame
    local = os.path.join(outdir, name + ".csv")
    pull(serial, package, remote, local)
    log(found.string[found.start():].strip())
    log("pulled to %s" % local)
    return local


def cmd_capture(args):
    failed = 0
    for i in range(args.count):
        tag = args.tag if args.count == 1 else "%s-%d" % (args.tag, i + 1)
        if not capture(args.serial, args.package, tag, timeout=args.timeout):
            failed += 1
        if i + 1 < args.count:
            time.sleep(args.interval)
    if failed:
        raise SystemExit("%d of %d captures failed" % (failed, args.count))


def cmd_report(args):
    labels = args.labels or ("unreal" if args.ue4_labels else None)
    report.run_report(args.csv, pass_filter=args.pass_filter, filters=args.filter, group_by=args.group_by,
                      order_by=args.order_by, target=args.target, top=args.top,
                      label_format=labels, all_label_forms=args.ue4_labels)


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

    s = sub.add_parser("capture", help="capture the next frame and pull its CSV")
    s.add_argument("--serial", required=True)
    s.add_argument("--package", required=True)
    s.add_argument("--tag", default="")
    s.add_argument("--timeout", type=int, default=60)
    s.add_argument("--count", type=int, default=1)
    s.add_argument("--interval", type=float, default=2.0)
    s.set_defaults(fn=cmd_capture)

    s = sub.add_parser("report", help="rank meshes, draws or passes of captured CSVs by pixels per triangle")
    s.add_argument("csv", nargs="+")
    s.add_argument("--pass", dest="pass_filter", default=None,
                   help="only draws whose label path contains the text; struct:<text> matches the render pass structure instead")
    s.add_argument("--group-by", choices=report.GROUP_KEYS, default="mesh", help="one row per mesh (default), per draw or per pass")
    s.add_argument("--order-by", default="wasted_triangle", metavar="COLUMN[:asc|:desc]",
                   help="sort the rows (default wasted_triangle, descending); without a direction ppt and text sort ascending, other numbers descending")
    s.add_argument("--filter", action="append", default=[], metavar='"COLUMN OP VALUE"',
                   help="keep only draws that match, e.g. \"visible_pixels=0\", \"mesh~SM_Fence*\"; op = != < <= > >= ~ !~; repeat to combine")
    s.add_argument("--target", type=float, default=1.0, help="target PPT that wasted_triangle and wasted_percent compare against (default 1)")
    s.add_argument("--top", type=int, default=40, help="rows to show (default 40)")
    s.add_argument("--labels", help="label format: a built-in name (unreal, generic) or a .config file; chosen from the labels when omitted")
    s.add_argument("--ue4-labels", action="store_true", help="Unreal 5.4 and earlier: read a bare `<material> <mesh>` label as a single-instance mesh")
    s.set_defaults(fn=cmd_report)

    args = p.parse_args()
    args.fn(args)


if __name__ == "__main__":
    main()
