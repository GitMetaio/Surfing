#!/usr/bin/env python3
"""Validate pull request titles and maintain a guidance comment."""

import json
import os
import re
import sys
import urllib.error
import urllib.request

TITLE_RE = re.compile(
    r"^(feat|fix|perf|refactor|docs|chore|build|ci|test|style|revert)"
    r"(\([A-Za-z0-9._-]+\))?!?: \S.*$"
)

MARKER = "<!-- pr-title-check -->"
GUIDANCE = """<!-- pr-title-check -->
## PR Title Check Failed

**required format**

`type(scope): description`

**allowed types**

`feat`, `fix`, `perf`, `refactor`, `docs`, `chore`, `build`, `ci`, `test`, `style`, `revert`

**notes**

- `scope` is optional
- the title will be rechecked automatically after editing"""


def api_request(method, path, token, payload=None, allow_not_found=False):
    url = f"https://api.github.com{path}"
    data = None
    headers = {
        "Authorization": f"Bearer {token}",
        "Accept": "application/vnd.github+json",
        "User-Agent": "surfing-pr-title-check",
    }
    if payload is not None:
        data = json.dumps(payload).encode("utf-8")
        headers["Content-Type"] = "application/json"
    request = urllib.request.Request(url, data=data, headers=headers, method=method)
    try:
        with urllib.request.urlopen(request, timeout=30) as response:
            body = response.read().decode("utf-8")
            return json.loads(body) if body else None
    except urllib.error.HTTPError as exc:
        if allow_not_found and exc.code == 404:
            return None
        detail = exc.read().decode("utf-8", errors="replace")
        raise RuntimeError(f"{method} {path} failed: {exc.code} {detail}") from exc


def list_guidance_comments(repo, pr_number, token):
    comments = []
    page = 1
    while True:
        batch = api_request(
            "GET",
            f"/repos/{repo}/issues/{pr_number}/comments?per_page=100&page={page}",
            token,
        )
        if not batch:
            break
        for comment in batch:
            user = (comment.get("user") or {}).get("login")
            body = comment.get("body") or ""
            if user == "github-actions[bot]" and MARKER in body:
                comments.append(comment)
        if len(batch) < 100:
            break
        page += 1
    return comments


def delete_comment(repo, comment_id, token):
    api_request(
        "DELETE",
        f"/repos/{repo}/issues/comments/{comment_id}",
        token,
        allow_not_found=True,
    )


def main():
    title = os.environ.get("PR_TITLE", "").strip()
    pr_number = os.environ.get("PR_NUMBER", "")
    repo = os.environ.get("REPO", "")
    token = os.environ.get("GITHUB_TOKEN", "")

    if not pr_number or not repo or not token:
        print("missing PR_NUMBER, REPO or GITHUB_TOKEN", file=sys.stderr)
        return 1

    valid = bool(TITLE_RE.fullmatch(title))
    try:
        comments = list_guidance_comments(repo, pr_number, token)
    except Exception as exc:  # noqa: BLE001 - comments are best effort
        print(f"warning: failed to list comments: {exc}", file=sys.stderr)
        comments = []

    if valid:
        for comment in comments:
            try:
                delete_comment(repo, comment["id"], token)
            except Exception as exc:  # noqa: BLE001
                print(
                    f"warning: failed to delete comment {comment['id']}: {exc}",
                    file=sys.stderr,
                )
        print("pr title is valid")
        return 0

    try:
        if comments:
            first = comments[0]["id"]
            api_request(
                "PATCH",
                f"/repos/{repo}/issues/comments/{first}",
                token,
                payload={"body": GUIDANCE},
            )
            for comment in comments[1:]:
                delete_comment(repo, comment["id"], token)
        else:
            api_request(
                "POST",
                f"/repos/{repo}/issues/{pr_number}/comments",
                token,
                payload={"body": GUIDANCE},
            )
    except Exception as exc:  # noqa: BLE001 - comment is best effort
        print(f"warning: failed to update guidance comment: {exc}", file=sys.stderr)
    print("pr title is invalid", file=sys.stderr)
    return 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as exc:  # noqa: BLE001
        print(f"error: {exc}", file=sys.stderr)
        sys.exit(1)
