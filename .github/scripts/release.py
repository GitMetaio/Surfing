#!/usr/bin/env python3
"""Generate grouped changelog notes from git commits with exact PR metadata."""

import argparse
import json
import os
import re
import subprocess
import sys
import urllib.request
from datetime import datetime
from zoneinfo import ZoneInfo

GROUP_ORDER = [
    ("Features", {"feat"}),
    ("Fixes", {"fix"}),
    ("Performance", {"perf"}),
    ("Refactor", {"refactor"}),
    ("Docs", {"docs"}),
    ("Others", {"chore", "build", "ci", "test", "style", "revert"}),
]

RELEASE_SUBJECT_PATTERNS = [
    re.compile(r"^chore:\s*push update v", re.IGNORECASE),
    re.compile(r"^chore\(apk\):\s*push\b.*\brelease\b", re.IGNORECASE),
    re.compile(r"^chore(?:\([^)]*\))?:\s*(?:release|bump version|update version)\b", re.IGNORECASE),
    re.compile(r"^chore\(changelog\):", re.IGNORECASE),
    re.compile(r"^chore:\s*update changelog\b", re.IGNORECASE),
    re.compile(r"^docs(?:\([^)]*\))?:\s*(?:update\s+)?changelog\b", re.IGNORECASE),
]

IGNORED_FILES = {
    "module.prop",
    "Surfing.json",
    "changelog.md",
    "README.md",
    "README_CN.md",
    "LICENSE",
    "build.sh",
}
IGNORED_PREFIXES = (
    ".github/",
    "app/version/",
    "app/icon/",
    "folder/",
    "docs/",
)
CONVENTIONAL_RE = re.compile(r"^([A-Za-z]+)(?:\([^)]*\))?!?:\s*")
PR_SUFFIX_RE = re.compile(r"\s*\(#(\d+)\)\s*$")


def run_git(*args):
    result = subprocess.run(
        ["git", *args],
        check=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
    )
    return result.stdout


def get_commits(base, head):
    raw = run_git(
        "log",
        "-z",
        "--first-parent",
        "--format=%H%x1f%P%x1f%s",
        f"{base}..{head}",
    )
    commits = []
    for record in raw.split("\0"):
        if not record:
            continue
        parts = record.split("\x1f", 2)
        if len(parts) != 3:
            continue
        full_sha, parents, subject = parts
        commits.append(
            {
                "sha": full_sha,
                "short": full_sha[:7],
                "parents": parents.split() if parents else [],
                "subject": subject.strip(),
            }
        )
    return commits


def changed_files(sha):
    out = run_git(
        "diff-tree",
        "--root",
        "--no-commit-id",
        "--name-only",
        "-r",
        sha,
    )
    return [line.strip() for line in out.splitlines() if line.strip()]


def is_ignored_path(path):
    return path in IGNORED_FILES or path.startswith(IGNORED_PREFIXES)


def is_release_commit(commit):
    subject = commit["subject"]
    for pattern in RELEASE_SUBJECT_PATTERNS:
        if pattern.search(subject):
            return True
    if len(commit["parents"]) > 1:
        return False
    files = changed_files(commit["sha"])
    if not files:
        return False
    if all(is_ignored_path(path) for path in files):
        return True
    return False


def filter_commits(commits):
    return [commit for commit in commits if not is_release_commit(commit)]


def normalize_pr_node(node):
    if not isinstance(node, dict):
        return node
    author = node.get("author")
    if not isinstance(author, dict):
        return node
    login = author.get("login")
    if author.get("__typename") == "Bot" and login and not login.endswith("[bot]"):
        node = dict(node)
        node["author"] = dict(author)
        node["author"]["login"] = f"{login}[bot]"
    return node


def choose_pr(nodes, subject):
    if not nodes:
        return None
    nodes = [normalize_pr_node(node) for node in nodes]
    suffix = PR_SUFFIX_RE.search(subject)
    if suffix:
        number = int(suffix.group(1))
        for node in nodes:
            if node.get("number") == number:
                return node
    for node in nodes:
        if node.get("merged"):
            return node
    return nodes[0]


def graphql_request(repo, token, commits):
    owner, name = repo.split("/", 1)
    aliases = []
    for index, commit in enumerate(commits):
        aliases.append(
            f'c{index}: object(oid: "{commit["sha"]}") {{ '
            "... on Commit { associatedPullRequests(first: 10) { nodes { "
            "number url title merged author { __typename login } } } } }"
        )
    query = (
        "query { repository(owner: "
        + json.dumps(owner)
        + ", name: "
        + json.dumps(name)
        + ") { "
        + " ".join(aliases)
        + " } }"
    )
    body = json.dumps({"query": query}).encode("utf-8")
    request = urllib.request.Request(
        "https://api.github.com/graphql",
        data=body,
        headers={
            "Authorization": f"Bearer {token}",
            "Accept": "application/vnd.github+json",
            "Content-Type": "application/json",
            "User-Agent": "surfing-changelog-generator",
        },
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=30) as response:
        payload = json.loads(response.read().decode("utf-8"))
    if payload.get("errors"):
        raise RuntimeError(f"GraphQL errors: {payload['errors']}")
    repository = (payload.get("data") or {}).get("repository") or {}
    found = {}
    for index, commit in enumerate(commits):
        obj = repository.get(f"c{index}") or {}
        nodes = ((obj.get("associatedPullRequests") or {}).get("nodes")) or []
        pr = choose_pr(nodes, commit["subject"])
        if pr:
            found[commit["sha"]] = pr
    return found


def rest_request(repo, token, commit):
    url = f"https://api.github.com/repos/{repo}/commits/{commit['sha']}/pulls"
    request = urllib.request.Request(
        url,
        headers={
            "Authorization": f"Bearer {token}",
            "Accept": "application/vnd.github+json",
            "User-Agent": "surfing-changelog-generator",
        },
    )
    with urllib.request.urlopen(request, timeout=30) as response:
        nodes = json.loads(response.read().decode("utf-8"))
    pr = choose_pr(nodes, commit["subject"])
    if not pr:
        return None
    return {
        "number": pr.get("number"),
        "url": pr.get("html_url"),
        "title": pr.get("title"),
        "merged": pr.get("merged_at") is not None,
        "author": {"login": (pr.get("user") or {}).get("login")},
    }


def fetch_prs(repo, token, commits):
    if not commits or not repo or not token:
        return {}
    result = {}
    batch_size = 40
    for offset in range(0, len(commits), batch_size):
        batch = commits[offset : offset + batch_size]
        try:
            result.update(graphql_request(repo, token, batch))
        except Exception as exc:  # noqa: BLE001 - fallback to REST
            print(f"warning: GraphQL PR lookup failed: {exc}", file=sys.stderr)
            for commit in batch:
                try:
                    pr = rest_request(repo, token, commit)
                    if pr:
                        result[commit["sha"]] = pr
                except Exception as rest_exc:  # noqa: BLE001
                    print(
                        f"warning: REST PR lookup failed for {commit['short']}: {rest_exc}",
                        file=sys.stderr,
                    )
    return result


def group_for(subject):
    match = CONVENTIONAL_RE.match(subject)
    if not match:
        return "Others"
    kind = match.group(1).lower()
    for name, kinds in GROUP_ORDER:
        if kind in kinds:
            return name
    return "Others"


def display_title(commit, pr):
    subject = commit["subject"]
    is_merge = len(commit["parents"]) > 1
    title = subject
    if pr:
        if is_merge and pr.get("title"):
            title = pr["title"].strip()
        else:
            suffix = PR_SUFFIX_RE.search(title)
            if suffix and suffix.group(1) == str(pr.get("number")):
                title = PR_SUFFIX_RE.sub("", title).strip()
    return title


def format_commit(commit, pr, repo):
    title = display_title(commit, pr)
    if pr:
        number = pr.get("number")
        url = pr.get("url") or f"https://github.com/{repo}/pull/{number}"
        line = f"- {commit['short']} {title} ([#{number}]({url}))"
        login = (pr.get("author") or {}).get("login")
        if login:
            line += f" by @{login}"
        return line
    return f"- {commit['short']} {title}"


def render_groups(commits, prs, repo):
    groups = {name: [] for name, _ in GROUP_ORDER}
    for commit in commits:
        pr = prs.get(commit["sha"])
        title = display_title(commit, pr)
        groups[group_for(title)].append(
            format_commit(commit, pr, repo)
        )
    sections = []
    for name, _ in GROUP_ORDER:
        lines = groups[name]
        if not lines:
            continue
        sections.append(f"### {name}\n" + "\n".join(lines))
    if not sections:
        return "_No changes._"
    return "\n\n".join(sections)


def compare_url(repo, base, head_sha):
    return f"https://github.com/{repo}/compare/{base}...{head_sha}"


def write_output(path, content):
    with open(path, "w", encoding="utf-8") as handle:
        handle.write(content)
        if not content.endswith("\n"):
            handle.write("\n")


def write_surfing_json(path, repo, version, version_code):
    data = {
        "version": version,
        "versionCode": int(version_code),
        "zipUrl": (
            f"https://github.com/{repo}/releases/latest/download/"
            f"Surfing_{version}_release.zip"
        ),
        "changelog": f"https://raw.githubusercontent.com/{repo}/main/changelog.md",
    }
    with open(path, "w", encoding="utf-8") as handle:
        json.dump(data, handle, ensure_ascii=False, indent=4)
        handle.write("\n")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--base", required=True)
    parser.add_argument("--head", default="HEAD")
    parser.add_argument("--repo", default=os.environ.get("GITHUB_REPOSITORY", ""))
    parser.add_argument(
        "--token",
        default=os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN") or "",
    )
    parser.add_argument(
        "--mode",
        choices=["alpha", "release", "changelog"],
        default="alpha",
    )
    parser.add_argument("--version", default="")
    parser.add_argument("--version-code", default="")
    parser.add_argument("--timestamp", default="")
    parser.add_argument("--output", required=True)
    parser.add_argument("--changelog-output", default="")
    parser.add_argument("--surfing-json-output", default="")
    args = parser.parse_args()

    if args.version or args.version_code or args.surfing_json_output:
        if not re.fullmatch(r"v\d+\.\d+\.\d+", args.version):
            raise SystemExit(
                f"invalid release version: {args.version!r} (expected vX.Y.Z)"
            )
    if args.version_code or args.surfing_json_output:
        if not args.version_code.isdigit() or int(args.version_code) <= 0:
            raise SystemExit(f"invalid versionCode: {args.version_code!r}")
    if args.surfing_json_output and not args.repo:
        raise SystemExit("--repo is required for --surfing-json-output")

    base_sha = run_git("rev-parse", f"{args.base}^{{commit}}").strip()
    head_sha = run_git("rev-parse", f"{args.head}^{{commit}}").strip()

    commits = get_commits(base_sha, head_sha)
    filtered = filter_commits(commits)
    prs = fetch_prs(args.repo, args.token, filtered)
    grouped = render_groups(filtered, prs, args.repo)

    timestamp = args.timestamp or datetime.now(ZoneInfo("Asia/Shanghai")).strftime(
        "%Y-%m-%d %H:%M:%S"
    )
    compare = compare_url(args.repo, args.base, head_sha)

    if args.mode == "alpha":
        header = (
            "Synchronize the latest code updates of branches and keep only the latest version\n"
            "\n"
            f"Release Timestamp: {timestamp}"
        )
        if grouped == "_No changes._":
            content = header
        else:
            content = (
                f"{header}\n"
                "\n"
                "## What's Changed\n"
                "\n"
                f"{grouped}\n"
                "\n"
                f"**Full Changelog**: {compare}"
            )
        write_output(args.output, content)
    elif args.mode == "release":
        content = (
            "# What's Changed\n"
            "\n"
            f"{grouped}\n"
            "\n"
            f"**Full Changelog**: {compare}"
        )
        write_output(args.output, content)
    else:
        if not args.version:
            raise SystemExit("--version is required for changelog mode")
        section = f"# {args.version}\n\n{grouped}"
        write_output(args.output, section)

    if args.changelog_output:
        if not args.version:
            raise SystemExit("--version is required for --changelog-output")
        section = f"# {args.version}\n\n{grouped}"
        write_output(args.changelog_output, section)

    if args.surfing_json_output:
        write_surfing_json(
            args.surfing_json_output,
            args.repo,
            args.version,
            args.version_code,
        )

    print(
        f"generated {args.mode}: commits={len(commits)} included={len(filtered)} prs={len(prs)}",
        file=sys.stderr,
    )


if __name__ == "__main__":
    main()
