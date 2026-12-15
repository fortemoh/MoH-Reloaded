"""Offline fixture for the Mac workflow's release decision and cancellation groups."""
import os
from pathlib import Path
import subprocess
import tempfile
from textwrap import dedent
import unittest


class ReleaseChanges(unittest.TestCase):
    def test_pushes(self):
        workflow = (Path(__file__).resolve().parents[2] / ".github/workflows/macos-metal.yml").read_text()
        decision = dedent(workflow.split("      run: |\n", 1)[1].split("\n  build:", 1)[0])
        self.assertNotIn("\nconcurrency:", workflow)
        build = workflow.split("\n  build:", 1)[1].split("\n  release:", 1)[0]
        self.assertIn("needs: release-changes", build)
        self.assertIn("group: ${{ github.workflow }}-${{ github.ref }}-${{ needs.release-changes.outputs.release }}", build)
        self.assertIn("group: release-downloads\n      cancel-in-progress: false", workflow)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            output = root / "output"

            def git(*args):
                return subprocess.check_output(["git", *args], cwd=tmp, text=True).strip()

            def change(*files):
                for name in files:
                    file = root / name
                    file.parent.mkdir(parents=True, exist_ok=True)
                    file.write_text(file.name)
                git("add", "--", *files)
                git("-c", "user.name=Fixture", "-c", "user.email=test@example.invalid", "commit", "-qm", "test")
                return git("rev-parse", "HEAD")

            def check(before, release, event="push"):
                output.write_text("")
                env = dict(os.environ, GITHUB_EVENT_NAME=event, BEFORE=before, GITHUB_OUTPUT=str(output))
                subprocess.run(["bash", "-eo", "pipefail", "-c", decision], cwd=tmp, env=env, check=True,
                               stdout=subprocess.PIPE)
                self.assertEqual(output.read_text().strip(), f"release={release}")

            git("init", "-q")
            first = change("README.md")
            check("0" * 40, 1)
            code = change("code/one.c")
            check(first, 1)
            docs = change("docs/page.html", "lib/README.md", "CHANGELOG.md")
            check(code, 0)
            check(code, 1, "workflow_dispatch")
            launcher = change("launcher/README.md")
            check(docs, 1)
            mixed = change(*(f"docs/{i}.txt" for i in range(320)), "port/release/INSTALL.txt")
            check(launcher, 1)
            git("mv", "code/one.c", "docs/one.c")
            change("README.md")
            check(mixed, 1)
            check(first, 1)
