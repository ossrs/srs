// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package main

import (
	"bytes"
	"fmt"
	"io"
	"strings"
	"testing"
)

// The go test output of a whole run that passed, and of whole runs whose
// cases, or group, failed.
const (
	outPassed       = "srs-integ main: 3 cases, 3 passed, 0 failed, 0 skipped, 0 known bugs\nok  \tsrs-integ/cases\t1.0s\n"
	outFailedCase   = "--- FAIL: TestA (0.10s)\n    --- FAIL: TestA/B (0.10s)\n        check.go:310: too slow\nFAIL\nsrs-integ main: 3 cases, 2 passed, 1 failed, 0 skipped, 0 known bugs\n  failed TestA/B\nFAIL\tsrs-integ/cases\t1.0s\n"
	outFailedGroup  = "--- FAIL: TestG (0.00s)\n    server.go:600: start SRS: exit 1\nFAIL\nsrs-integ main: 0 cases, 0 passed, 0 failed, 0 skipped, 0 known bugs\nFAIL\tsrs-integ/cases\t1.0s\n"
	outFailedPanic  = "--- FAIL: TestA (0.10s)\n    --- FAIL: TestA/B (0.10s)\npanic: runtime error [recovered]\nFAIL\tsrs-integ/cases\t1.0s\n"
	outFailedNoName = "srs-integ: stop the Common server: exit 1\nsrs-integ main: 3 cases, 3 passed, 0 failed, 0 skipped, 0 known bugs\nFAIL\tsrs-integ/cases\t1.0s\n"
)

// fakeGoTest answers each go test run with the next of outputs, and records
// the args of each run.
type fakeGoTest struct {
	outputs []string
	args    [][]string
}

func (f *fakeGoTest) run(dir string, args []string, out io.Writer) int {
	f.args = append(f.args, args)
	o := outPassed
	if len(f.args) <= len(f.outputs) {
		o = f.outputs[len(f.args)-1]
	}
	io.WriteString(out, o)
	if strings.Contains(o, "\nFAIL") || strings.HasPrefix(o, "--- FAIL") {
		return 1
	}
	return 0
}

func TestTestCases(t *testing.T) {
	args := []string{"-rerun", "2", "--", "-count=1", "-parallel", "24", "-args", "-integ.limit-scale=4"}
	cases := []struct {
		name    string
		args    []string
		outputs []string
		code    int
		runs    []string
		stdout  string
	}{
		{"PassedOnce", args, []string{outPassed}, 0,
			[]string{"-count=1 -parallel 24 -args -integ.limit-scale=4"}, ""},
		{"FlakyCase", args, []string{outFailedCase, outPassed}, 0,
			[]string{"-count=1 -parallel 24 -args -integ.limit-scale=4", "-count=1 -parallel 24 -run ^TestA$/^(B)$ -args -integ.limit-scale=4"},
			"srs-integ test: flaky, failed and then passed: TestA/B"},
		{"FailedEveryTime", args, []string{outFailedCase, outFailedCase, outFailedCase}, 1,
			[]string{"-count=1 -parallel 24 -args -integ.limit-scale=4", "-count=1 -parallel 24 -run ^TestA$/^(B)$ -args -integ.limit-scale=4",
				"-count=1 -parallel 24 -run ^TestA$/^(B)$ -args -integ.limit-scale=4"},
			"srs-integ test: failed: TestA/B"},
		{"FlakyOnSecondRerun", args, []string{outFailedCase, outFailedCase, outPassed}, 0, nil, "flaky, failed and then passed: TestA/B"},
		{"FailedGroupWhole", args, []string{outFailedGroup, outPassed}, 0,
			[]string{"-count=1 -parallel 24 -args -integ.limit-scale=4", "-count=1 -parallel 24 -run ^TestG$ -args -integ.limit-scale=4"}, ""},
		{"PanicNotAgain", args, []string{outFailedPanic}, 1, []string{"-count=1 -parallel 24 -args -integ.limit-scale=4"}, ""},
		{"NoCaseNotAgain", args, []string{outFailedNoName}, 1, []string{"-count=1 -parallel 24 -args -integ.limit-scale=4"}, ""},
		{"RerunZero", []string{"--", "-count=1"}, []string{outFailedCase}, 1, []string{"-count=1"}, "srs-integ test: failed: TestA/B"},
		{"NoArgs", nil, []string{outPassed}, 0, []string{""}, ""},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			f := &fakeGoTest{outputs: tc.outputs}
			var stdout, stderr bytes.Buffer
			code := testCases(tc.args, &stdout, &stderr, f.run)
			if code != tc.code {
				t.Errorf("exit code %v, want %v; stdout %q", code, tc.code, stdout.String())
			}
			if tc.runs != nil {
				var got []string
				for _, a := range f.args {
					got = append(got, strings.Join(a, " "))
				}
				if fmt.Sprintf("%q", got) != fmt.Sprintf("%q", tc.runs) {
					t.Errorf("go test runs %q, want %q", got, tc.runs)
				}
			}
			if tc.stdout != "" && !strings.Contains(stdout.String(), tc.stdout) {
				t.Errorf("stdout %q, want it to contain %q", stdout.String(), tc.stdout)
			}
			if strings.Contains(stdout.String(), "flaky") && tc.code != 0 {
				t.Errorf("stdout %q names a flaky case of a failed run", stdout.String())
			}
		})
	}
}

// A flaky case is named only after a rerun that ended: a rerun that panicked
// may not have run the other cases it took.
func TestTestCases_RerunPanicNamesNoFlaky(t *testing.T) {
	two := strings.Replace(outFailedCase, "    --- FAIL: TestA/B (0.10s)\n", "    --- FAIL: TestA/B (0.10s)\n    --- FAIL: TestA/C (0.10s)\n", 1)
	f := &fakeGoTest{outputs: []string{two, outFailedPanic}}
	var stdout, stderr bytes.Buffer
	if code := testCases([]string{"-rerun", "2"}, &stdout, &stderr, f.run); code != 1 {
		t.Errorf("exit code %v, want 1", code)
	}
	if len(f.args) != 2 {
		t.Errorf("%v go test runs, want 2, no rerun after the panic", len(f.args))
	}
	if strings.Contains(stdout.String(), "flaky") {
		t.Errorf("stdout %q, want no flaky case", stdout.String())
	}
}

func TestTestCases_Usage(t *testing.T) {
	f := &fakeGoTest{}
	var stdout, stderr bytes.Buffer
	if code := testCases([]string{"-h"}, &stdout, &stderr, f.run); code != 0 || !strings.Contains(stdout.String(), "Usage: srs-integ test") {
		t.Errorf("help: exit code %v, stdout %q", code, stdout.String())
	}
	stdout.Reset()
	if code := testCases([]string{"-nothing"}, &stdout, &stderr, f.run); code != 2 || !strings.Contains(stderr.String(), "Usage: srs-integ test") {
		t.Errorf("bad flag: exit code %v, stderr %q", code, stderr.String())
	}
	if len(f.args) != 0 {
		t.Errorf("go test ran %v times, want none", len(f.args))
	}
}

func TestFailedTests(t *testing.T) {
	out := "--- FAIL: TestA (0.10s)\n    --- FAIL: TestA/B (0.10s)\n    --- FAIL: TestA/C (0.10s)\n--- FAIL: TestG (0.00s)\n" +
		"--- FAIL: TestA (0.10s)\n    --- FAIL: TestA/B (0.10s)\nsome log --- FAIL: TestX (1s)\n"
	if got, want := fmt.Sprint(failedTests(out)), "[TestA/B TestA/C TestG]"; got != want {
		t.Errorf("failed %v, want %v", got, want)
	}
}

func TestRerunPatterns(t *testing.T) {
	cases := []struct {
		failed []string
		want   string
	}{
		{[]string{"TestA/B"}, "[^TestA$/^(B)$]"},
		{[]string{"TestA/B", "TestC/D", "TestA/E"}, "[^TestA$/^(B|E)$ ^TestC$/^(D)$]"},
		{[]string{"TestA/B", "TestA"}, "[^TestA$]"},
		{[]string{"TestA", "TestA/B"}, "[^TestA$]"},
		{[]string{"TestA/B/C"}, "[^TestA$/^(B)$]"},
		{[]string{"TestA/B.c+d"}, `[^TestA$/^(B\.c\+d)$]`},
	}
	for _, tc := range cases {
		if got := fmt.Sprint(rerunPatterns(tc.failed)); got != tc.want {
			t.Errorf("patterns of %v: %v, want %v", tc.failed, got, tc.want)
		}
	}
}

func TestWithRun(t *testing.T) {
	cases := []struct {
		args []string
		want string
	}{
		{[]string{"-count=1", "-args", "-integ.timer"}, "[-count=1 -run P -args -integ.timer]"},
		{[]string{"-count=1", "-run", "^TestTimer_", "-args", "-integ.timer"}, "[-count=1 -run ^TestTimer_ -run P -args -integ.timer]"},
		{[]string{"-count=1"}, "[-count=1 -run P]"},
		{nil, "[-run P]"},
	}
	for _, tc := range cases {
		if got := fmt.Sprint(withRun(tc.args, "P")); got != tc.want {
			t.Errorf("withRun %v: %v, want %v", tc.args, got, tc.want)
		}
	}
}
