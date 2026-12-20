// Copyright (c) 2026 Winlin
//
// SPDX-License-Identifier: MIT
package main

import (
	"bytes"
	"errors"
	"flag"
	"fmt"
	"io"
	"os/exec"
	"regexp"
	"strings"
)

const testUsage = `Usage: srs-integ test [-dir dir] [-rerun n] [-- go test flags [-args suite flags]]

Run the cases with go test in dir, then run the cases that failed again, at
most n more times, each time only the ones that failed the time before. It
passes when that last run passes, and names each case that failed and then
passed, so a flaky case is still seen.

A run that did not end with the suite's summary, such as one that panicked or
timed out, or that failed with no case named, is not run again, since some
cases may not have run.

`

// goTestFunc runs go test in dir with args, writes its output to out, and
// returns its exit code.
type goTestFunc func(dir string, args []string, out io.Writer) int

// runGoTest is the goTestFunc that runs the go command.
func runGoTest(dir string, args []string, out io.Writer) int {
	cmd := exec.Command("go", append([]string{"-C", dir, "test"}, args...)...)
	// The same writer for both, so exec writes to it from one goroutine.
	cmd.Stdout, cmd.Stderr = out, out
	err := cmd.Run()
	var exit *exec.ExitError
	switch {
	case err == nil:
		return 0
	case errors.As(err, &exit):
		return exit.ExitCode()
	default:
		fmt.Fprintln(out, err)
		return 1
	}
}

// testCases runs the test command with goTest and returns its exit code.
func testCases(args []string, stdout, stderr io.Writer, goTest goTestFunc) int {
	fs := flag.NewFlagSet("test", flag.ContinueOnError)
	fs.SetOutput(io.Discard)
	dir := fs.String("dir", "cmd/integ/cases", "the directory of the cases, where go test runs")
	rerun := fs.Int("rerun", 0, "how many more times to run the cases that failed")
	if err := fs.Parse(args); err != nil {
		if err == flag.ErrHelp {
			fmt.Fprint(stdout, testUsage)
			fs.SetOutput(stdout)
			fs.PrintDefaults()
			return 0
		}
		fmt.Fprintln(stderr, err)
		fmt.Fprint(stderr, testUsage)
		fs.SetOutput(stderr)
		fs.PrintDefaults()
		return 2
	}
	goArgs := fs.Args()

	code, failed, again := runCases(goTest, *dir, goArgs, stdout)
	var flaky []string
	for i := 0; i < *rerun && code != 0 && again; i++ {
		fmt.Fprintf(stdout, "srs-integ test: run again the %d that failed: %v\n", len(failed), strings.Join(failed, " "))
		before := failed
		code, failed, again = 0, nil, true
		for _, pattern := range rerunPatterns(before) {
			c, f, a := runCases(goTest, *dir, withRun(goArgs, pattern), stdout)
			if c != 0 {
				code = c
				failed = append(failed, f...)
				again = again && a
			}
		}
		// A run that did not end may not have run every case it took.
		if code == 0 || again {
			flaky = append(flaky, without(before, failed)...)
		}
	}

	if len(flaky) > 0 {
		fmt.Fprintf(stdout, "srs-integ test: flaky, failed and then passed: %v\n", strings.Join(flaky, " "))
	}
	if code != 0 && len(failed) > 0 {
		fmt.Fprintf(stdout, "srs-integ test: failed: %v\n", strings.Join(failed, " "))
	}
	return code
}

// runCases runs go test once. It returns its exit code, the tests that
// failed, and whether they can run again: the run ended with the suite's
// summary, did not panic, and named a failed test.
func runCases(goTest goTestFunc, dir string, args []string, stdout io.Writer) (int, []string, bool) {
	var out bytes.Buffer
	code := goTest(dir, args, io.MultiWriter(stdout, &out))
	if code == 0 {
		return 0, nil, false
	}
	failed := failedTests(out.String())
	return code, failed, len(failed) > 0 && completed(out.String())
}

var (
	failLine    = regexp.MustCompile(`(?m)^\s*--- FAIL: (\S+) \(`)
	summaryLine = regexp.MustCompile(`(?m)^srs-integ \w+: \d+ cases, `)
	panicLine   = regexp.MustCompile(`(?m)^panic: `)
)

// failedTests returns the tests that go test output names as failed, in
// order: the cases, and a group only when none of its cases failed, as when
// its server did not start.
func failedTests(out string) []string {
	var names []string
	seen := map[string]bool{}
	for _, m := range failLine.FindAllStringSubmatch(out, -1) {
		if !seen[m[1]] {
			seen[m[1]] = true
			names = append(names, m[1])
		}
	}

	var leaves []string
	for _, name := range names {
		parent := false
		for _, other := range names {
			if strings.HasPrefix(other, name+"/") {
				parent = true
				break
			}
		}
		if !parent {
			leaves = append(leaves, name)
		}
	}
	return leaves
}

// completed reports whether go test output ends a whole run: it has the
// suite's summary, which the suite prints after every case ended, and no
// panic, which ends the process before the cases after it run.
func completed(out string) bool {
	return summaryLine.MatchString(out) && !panicLine.MatchString(out)
}

// rerunPatterns returns a go test -run pattern for each group of the failed
// tests, in order: the group with only its failed cases, or the whole group
// when the group itself failed.
func rerunPatterns(failed []string) []string {
	var groups []string
	cases := map[string][]string{}
	whole := map[string]bool{}
	for _, name := range failed {
		group, c, _ := strings.Cut(name, "/")
		if _, ok := cases[group]; !ok && !whole[group] {
			groups = append(groups, group)
		}
		if c == "" {
			whole[group] = true
			continue
		}
		c, _, _ = strings.Cut(c, "/")
		cases[group] = append(cases[group], regexp.QuoteMeta(c))
	}

	var patterns []string
	for _, group := range groups {
		pattern := "^" + regexp.QuoteMeta(group) + "$"
		if !whole[group] {
			pattern += "/^(" + strings.Join(cases[group], "|") + ")$"
		}
		patterns = append(patterns, pattern)
	}
	return patterns
}

// withRun returns the go test args with -run pattern before -args, after the
// other go test flags, so it is the -run that counts.
func withRun(args []string, pattern string) []string {
	i := len(args)
	for j, arg := range args {
		if arg == "-args" || arg == "--args" {
			i = j
			break
		}
	}
	out := append([]string(nil), args[:i]...)
	out = append(out, "-run", pattern)
	return append(out, args[i:]...)
}

// without returns the names in all that are not in some.
func without(all, some []string) []string {
	drop := map[string]bool{}
	for _, name := range some {
		drop[name] = true
	}
	var out []string
	for _, name := range all {
		if !drop[name] {
			out = append(out, name)
		}
	}
	return out
}
