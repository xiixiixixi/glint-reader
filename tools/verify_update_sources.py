"""发布后核对设备实际下载。/ Verify the device endpoints after publication."""
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import time

from publish_update_mirror import version_number

OK = "通过"
CURL = ("curl", "--disable", "--http1.1", "--silent", "--fail", "--connect-timeout", "5",
        "--header", "Accept-Encoding: identity")


def fetch(url, limit=8192, timeout=10, retries=0):
    # 与设备相同，不跟随重定向，不加随机参数。/ Use the device URL without redirects or cache busters.
    result = subprocess.run([
        *CURL, "--max-time", str(timeout),
        "--max-filesize", str(limit), "--retry", str(retries), "--retry-max-time", "12",
        "--write-out", "%{http_code}", url,
    ], capture_output=True)
    if result.returncode or len(result.stdout) > limit + 3 or not result.stdout.endswith(b"200"):
        raise OSError("Download failed")
    return result.stdout[:-3]


def release_matches(repo, version):
    base = f"https://github.com/{repo}/releases/"
    result = subprocess.run([
        *CURL, "--max-time", "10", "--output", os.devnull,
        "--write-out", "%{http_code} %header{location}", base + "latest",
    ], capture_output=True)
    return result.returncode == 0 and result.stdout == f"302 {base}tag/{version}".encode()


def refresh(path):
    try:
        reply = json.loads(fetch("https://purge.jsdelivr.net" + path, retries=2))
        detail = reply["paths"][path]
        if detail["throttled"] is True:
            print(f"::warning::刷新请求已被限流 {path}")
            return "被限流"
        providers = detail["providers"]
        if (reply["status"] == "finished" and detail["throttled"] is False and providers
                and all(ok is True for ok in providers.values())):
            return "已受理"
    except (OSError, ValueError, TypeError, KeyError, AttributeError):
        pass
    print(f"::warning::缓存刷新未确认 {path}")
    return "未确认"


def check(url, expected, pinned):
    try:
        actual = json.loads(fetch(url, 2048))
        if not isinstance(actual, dict):
            return "清单无效"
        if actual != expected:
            version = actual.get("version")
            if (isinstance(version, str) and version != expected["version"]
                    and re.fullmatch(r"v[0-9]+\.[0-9]+\.[0-9]+", version)):
                return f"返回 {version}"
            return "清单不符"
        if pinned:
            image = fetch(url.removesuffix("update.json") + "Read_Pico.bin", expected["size"], 25)
            if len(image) != expected["size"] or hashlib.sha256(image).hexdigest() != expected["sha256"]:
                return "固件不符"
        return OK
    except (OSError, ValueError):
        return "读取失败"


def verify(repo, expected):
    owner, project = repo.split("/")
    version = expected["version"]
    alias = "stable/update.json" if version_number(version) >= (0, 3, 1) else "update.json"
    branch = f"/gh/{repo}@updates/"
    sources = {
        "官网": (f"https://{owner}.github.io/{project}/", "update.json"),
        "原始文件": (f"https://raw.githubusercontent.com/{repo}/updates/", alias),
        **{name: (f"https://{name}.jsdelivr.net{branch}", alias)
           for name in ("gcore", "testingcf", "fastly")},
    }
    lines = [f"## {version} 在线升级核验", "", "以下结果仅代表本次发布节点。", ""]
    if os.environ.get("REFRESH_CACHE") == "true":
        for path in sorted({"update.json", alias}):
            lines.append(f"- {path} 刷新请求{refresh(branch + path)}")
    else:
        lines.append("- 固件未变，跳过刷新，仍核验各入口。")

    # 刷新服务的回执不能代替下载核验。/ A purge receipt cannot confirm what a reader gets.
    urls = {}
    for name, (base, legacy) in sources.items():
        urls[name, False] = base + legacy
        urls[name, True] = base + f"firmware/{version}/update.json"
    results = {}
    published = False
    with ThreadPoolExecutor(max_workers=len(urls) + 1) as pool:
        for delay in (0, 10, 25):
            pending = [key for key in urls if results.get(key) != OK]
            if published and not pending:
                break
            time.sleep(delay)
            jobs = {key: pool.submit(check, urls[key], expected, key[1]) for key in pending}
            published = published or release_matches(repo, version)
            results.update({key: job.result() for key, job in jobs.items()})

    legacy_ok = any(results[name, False] == OK for name in sources)
    lines.append(f"- 正式版本跳转{'核验通过' if published else '未通过核验'}")
    if not published:
        print(f"::warning::正式发布页未确认跳转至 {version}")
    if not legacy_ok:
        lines.append("- **所有旧版入口均未核验到本次更新**")
        print("::warning::所有旧版入口均未核验到本次更新")
    lines.extend(["", "| 来源 | 旧版入口清单 | 独立清单及固件 |", "|---|---|---|"])
    for name in sources:
        legacy, pinned = results[name, False], results[name, True]
        lines.append(f"| {name} | {legacy} | {pinned} |")
        if legacy != OK or pinned != OK:
            print(f"::warning::{name} 旧版入口（{legacy}），独立清单及固件（{pinned}）")
    with open(os.environ["GITHUB_STEP_SUMMARY"], "a", encoding="utf-8") as summary:
        print("\n".join(lines), file=summary)
    if not published and not legacy_ok:
        raise SystemExit("正式发布页和所有旧版入口均未确认新版本")
    if not any(results[name, True] == OK for name in sources):
        raise SystemExit("未能从任何发布地址核验完整固件")


if __name__ == "__main__":
    verify(os.environ["GITHUB_REPOSITORY"], json.loads(Path("update.json").read_bytes()))
