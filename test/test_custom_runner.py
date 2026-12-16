"""Report the USB bridge's Python unit tests through PlatformIO."""

from pathlib import Path
import sys
import unittest

import click
from platformio.test.result import TestCase, TestStatus
from platformio.test.runners.base import TestRunnerBase


class PlatformIOResult(unittest.TestResult):
    def __init__(self, suite):
        super().__init__()
        self.suite = suite

    def record(self, test, status, message=None):
        case = TestCase(test.id().rsplit(".", 1)[-1], status, message=message)
        self.suite.add_case(case)
        click.echo(case.humanize())

    def addSuccess(self, test):
        super().addSuccess(test)
        self.record(test, TestStatus.PASSED)

    def addFailure(self, test, err):
        super().addFailure(test, err)
        self.record(test, TestStatus.FAILED, self.failures[-1][1])

    def addError(self, test, err):
        super().addError(test, err)
        self.record(test, TestStatus.FAILED, self.errors[-1][1])

    def addSkip(self, test, reason):
        super().addSkip(test, reason)
        self.record(test, TestStatus.SKIPPED, reason)


class CustomTestRunner(TestRunnerBase):
    def stage_building(self):
        # The USB bridge is Python and executes directly on the host.
        pass

    def stage_testing(self):
        if self.options.without_testing:
            return
        project = Path(self.project_config.path).resolve().parent
        sys.path.insert(0, str(project))
        try:
            tests = unittest.defaultTestLoader.discover(
                str(project / "test"), pattern="test_usb_library.py"
            )
            if not tests.countTestCases():
                raise RuntimeError("No USB bridge tests were discovered")
            tests.run(PlatformIOResult(self.test_suite))
        finally:
            sys.path.remove(str(project))
