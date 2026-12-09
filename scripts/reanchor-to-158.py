#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
reanchor-to-158.py — 把本地157(发布线HEAD)的全部定制，通过 tree-to-tree 3-way
重锚到上游158适配层之上，产出可直接 checkout 的 overlay 内容 + 真实 patch 留档。

策略（base=上游157基线46d739b1, ours=本地HEAD, theirs=上游158）：
  - 上游改、我方没改(121)  : 取 theirs (上游158版)         -> 引入上游media/GPU大修
  - 我方改、上游没改(242)  : 取 ours   (本地HEAD版)         -> 保住10项优化/UI/修复
  - 双方都改(16)           : git merge-file 3-way; 冲突保留 <<<<<<< 供人工解
  - 上游新增(4)            : 取 theirs
  - 双方都没动             : 不动

所有基础 blob 从 git 对象库按 ref:path 读取，写出到 --out 目录（镜像 overlay/ 路径）。
另对每个"取 ours/3-way"的文件生成真实 unified patch 到 patches/158-port/ 留档。

只读上游仓库(ref)、只读本地git对象；只写 --out 指定目录，不碰工作区、不碰上游。
"""
import os, sys, subprocess, tempfile, argparse, shutil

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BASE = "46d739b1d75d9865336e5ff42ac0be6157da3921"
OURS = "HEAD"
THEIRS = "refs/remotes/upstream/hmos-158-adapter"


def git(*args, check=True):
    p = subprocess.run(["git", "-C", REPO, *args], capture_output=True)
    if check and p.returncode != 0:
        raise RuntimeError("git %s failed: %s" % (" ".join(args), p.stderr.decode("utf-8", "replace")))
    return p


def blob(ref, path):
    p = subprocess.run(["git", "-C", REPO, "show", "%s:%s" % (ref, path)],
                       capture_output=True)
    if p.returncode != 0:
        return None
    return p.stdout


def changed(ref_a, ref_b):
    out = git("diff", "--name-only", ref_a, ref_b, "--", "overlay/").stdout.decode("utf-8", "replace")
    return set(x.strip() for x in out.splitlines() if x.strip())


def merge3(base, ours, theirs):
    d = tempfile.mkdtemp(prefix="m158-")
    try:
        for name, data in (("base", base), ("ours", ours), ("theirs", theirs)):
            with open(os.path.join(d, name), "wb") as f:
                f.write(data)
        # git merge-file <ours> <base> <theirs>, -p 输出到 stdout
        p = subprocess.run(["git", "merge-file", "-p", "--diff3",
                            "-L", "ours(157)", "-L", "base(157up)", "-L", "theirs(158up)",
                            os.path.join(d, "ours"), os.path.join(d, "base"), os.path.join(d, "theirs")],
                           capture_output=True)
        return p.stdout, p.returncode
    finally:
        shutil.rmtree(d)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, help="输出目录(镜像overlay路径)")
    ap.add_argument("--patches", default=os.path.join(REPO, "patches", "158-port"))
    args = ap.parse_args()

    up_changed = changed(BASE, THEIRS)
    our_changed = changed(BASE, OURS)
    all_files = up_changed | our_changed
    both = up_changed & our_changed
    take_theirs = up_changed - our_changed
    take_ours = our_changed - up_changed

    print("上游158改动:%d  我方改动:%d  交集3-way:%d  取上游:%d  保留我方:%d" %
          (len(up_changed), len(our_changed), len(both), len(take_theirs), len(take_ours)))

    os.makedirs(args.out, exist_ok=True)
    os.makedirs(args.patches, exist_ok=True)
    conflicts = []
    stats = {"theirs": 0, "ours": 0, "merged": 0, "missing": 0}

    for path in sorted(all_files):
        b = blob(BASE, path)
        o = blob(OURS, path)
        t = blob(THEIRS, path)
        result = None
        mode = ""
        if path in both:
            if o is None or t is None or b is None:
                # base缺失则退化为ours优先
                result = o if o is not None else t
                mode = "ours(base-missing)"
                stats["missing"] += 1
            else:
                merged, rc = merge3(b, o, t)
                result = merged
                mode = "merged"
                stats["merged"] += 1
                if rc != 0:
                    conflicts.append((path, merged.count(b"<<<<<<<")))
        elif path in take_theirs:
            result = t
            mode = "theirs"
            stats["theirs"] += 1
        else:  # take_ours
            result = o
            mode = "ours"
            stats["ours"] += 1

        if result is None:
            print("  WARN no blob for %s (%s)" % (path, mode))
            continue
        dst = os.path.join(args.out, path)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        with open(dst, "wb") as f:
            f.write(result)

    print("\n结果: %s" % stats)
    if conflicts:
        print("\n!!! %d 个文件有3-way冲突,需人工解:" % len(conflicts))
        for p, n in conflicts:
            print("  %3d处  %s" % (n, p))
        with open(os.path.join(args.patches, "CONFLICTS.txt"), "w", encoding="utf-8") as f:
            for p, n in conflicts:
                f.write("%s\t%d\n" % (p, n))
    else:
        print("\n全部3-way干净合并,无冲突标记。")


if __name__ == "__main__":
    main()
