#!/usr/bin/env python3
"""Real-process semantic cases for the first runtime boundary."""

from __future__ import annotations

import os
import pathlib
import pathlib
import subprocess
import sys
import tempfile


EXECUTABLE = pathlib.Path(sys.argv[1]).resolve()


def run(command: str, *, input_data: str = "", cwd: pathlib.Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run([str(EXECUTABLE), "-c", command], input=input_data, text=True,
                          capture_output=True, cwd=cwd, check=False)


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)



def check_wait_for_stopped_child() -> None:
    # The process enters wait before its controlled child stops itself.
    # Keep an exact PID for cleanup if the old runtime blocks until exit.
    import signal

    command = (
        r"""python3 -c 'import os, signal, time; time.sleep(0.25); os.kill(os.getpid(), signal.SIGSTOP); raise SystemExit(23)' & """
        r"""printf 'child:%s\n' "$!"; wait "$!"; printf 'stop:%s\n' "$?"; """
        r"""bg %1; wait "$!"; printf 'done:%s\n' "$?" """
    )
    child = subprocess.Popen([str(EXECUTABLE), "-c", command], stdout=subprocess.PIPE,
                             stderr=subprocess.PIPE, text=True, start_new_session=True)
    try:
        try:
            out, err = child.communicate(timeout=4)
        except subprocess.TimeoutExpired as exc:
            raw = exc.output or b""
            data = raw.decode(errors="replace") if isinstance(raw, bytes) else raw
            for line in data.splitlines():
                if line.startswith("child:") and line[6:].isdigit():
                    try:
                        os.kill(int(line[6:]), signal.SIGKILL)
                    except ProcessLookupError:
                        pass
            child.kill()
            child.communicate(timeout=2)
            raise AssertionError("wait did not report controlled child stop while blocked")
        require(child.returncode == 0, f"wait/resume failed: {out!r} {err!r}")
        lines=out.splitlines()
        require(len(lines)==3 and lines[0].startswith("child:"), f"unexpected wait output {out!r}")
        require(lines[1:] == [f"stop:{128 + signal.SIGSTOP}", "done:23"],
                f"stop/resume did not preserve statuses: {out!r} {err!r}")
    finally:
        if child.poll() is None:
            child.kill()
            child.wait(timeout=2)


def main() -> int:
    check_wait_for_stopped_child()
    plain = run('printf "%s\\n" hello')
    require(plain.returncode == 0 and plain.stdout == "hello\n", "builtin printf failed")

    pipeline = run('printf "%s\\n" hello | tr a-z A-Z')
    require(pipeline.returncode == 0 and pipeline.stdout == "HELLO\n", "real pipeline failed")

    sequence = run('echo first; echo second')
    require(sequence.stdout.splitlines() == ["first", "second"], "sequence ordering failed")

    short_circuit = run('false && echo wrong; true || echo wrong; echo right')
    require(short_circuit.stdout == "right\n", "AND/OR short circuit failed")

    negated = run('! false')
    require(negated.returncode == 0, "negated pipeline status failed")

    pipefail = run('set -o pipefail; false | true')
    require(pipefail.returncode == 1, "pipefail did not preserve failed stage")

    parameters = run('name=splice; printf "[%s]\\n" "$name" "${missing:-fallback}"')
    require(parameters.returncode == 0 and parameters.stdout == "[splice]\n[fallback]\n", "parameter expansion failed")


    # Pattern and replacement are expanded as separate operands, not copied
    # literally. The outer quotes preserve replacement spaces; a quoted
    # pattern fragment is literal even if it contains glob metacharacters.
    replacement_cases = [
        r'''x=abcabc; p=b; r='X Y'; printf '<%s>\n' "${x/$p/$r}" "${x//$p/$r}"''',
        r'''x=abcabc; p='a*'; r='Z'; printf '<%s>\n' "${x/$p/$r}" "${x//$p/$r}"''',
        r'''x='a*b aab'; p='a*'; r=X; printf '<%s>\n' "${x//"$p"/$r}"''',
        r'''x='a/b/a'; r=Z; printf '<%s>\n' "${x//\//$r}"''',
        r'''x=abc; p=a; r=Q; printf '<%s>\n' "${x/#$p/$r}"''',
    ]
    for command in replacement_cases:
        expected = subprocess.run(["bash", "-c", command], text=True, capture_output=True, timeout=5)
        actual = run(command)
        require((actual.returncode, actual.stdout, actual.stderr) ==
                (expected.returncode, expected.stdout, expected.stderr),
                f"parameter replacement oracle differs: {command!r}: "
                f"actual={actual.stdout!r}/{actual.stderr!r}; expected={expected.stdout!r}/{expected.stderr!r}")

    nested_replacement_cases = [
        r'''x='a/b a/b'; unset p; printf '<%s>\n' "${x//${p:-a/b}/X}"''',
        r'''x='a/b a/b'; unset p q; printf '<%s>\n' "${x/${p:-${q:-a/b}}/Y}"''',
        r'''x='a/b a/b'; printf '<%s>\n' "${x//$(printf a/b)/Z}"''',
        r'''x='a/b'; unset p; printf '<%s>\n' "${x/${p:-a/b}/${p:-c/d}}"''',
    ]
    failures = []
    for command in nested_replacement_cases:
        expected = subprocess.run(["bash", "-c", command], text=True, capture_output=True, timeout=5)
        actual = run(command)
        if (actual.returncode, actual.stdout, actual.stderr) != (expected.returncode, expected.stdout, expected.stderr):
            failures.append((command, actual.stdout, actual.stderr, expected.stdout, expected.stderr))
    require(not failures, f"nested replacement delimiter oracle differs: {failures!r}")

    substitution = run('printf "result=%s\\n" "$(printf inner)"')
    require(substitution.returncode == 0 and substitution.stdout == "result=inner\n", "command substitution failed")

    arithmetic = run('printf "%s\\n" "$((1+2*3))"')
    require(arithmetic.returncode == 0 and arithmetic.stdout == "7\n", "arithmetic precedence failed")

    subshell = run('(cd /tmp); pwd')
    require(subshell.returncode == 0 and subshell.stdout.rstrip() == os.getcwd(), "subshell state leaked to parent")

    with tempfile.TemporaryDirectory() as folder:
        root = pathlib.Path(folder).resolve()
        (root / "source").mkdir()
        (root / "destination").mkdir()
        result = run(
            'PWD=$(/bin/pwd); pushd ../destination >/dev/null; mv ../source ../moved; '
            'popd >/dev/null || printf "failed\\n"; mv ../moved ../source; '
            'popd >/dev/null && printf "%s\\n" "$PWD"',
            cwd=root / "source",
        )
        require(
            result.returncode == 0
            and result.stdout.splitlines() == ["failed", str(root / "source")],
            f"popd must retain an unreachable stack entry for retry: {result}",
        )

    heredoc = run("cat <<EOF\nhello\nEOF\n")
    require(heredoc.returncode == 0 and heredoc.stdout == "hello\n", "here-document collection failed")

    combined = run("sh -c 'printf err >&2' |& tr a-z A-Z")
    require(combined.returncode == 0 and combined.stdout == "ERR" and combined.stderr == "", "|& stderr merge failed")
    ordered = run('printf err >&2 |& tr a-z A-Z')
    require(ordered.returncode == 0 and ordered.stdout == "" and ordered.stderr == "err",
            "|& must duplicate stderr after explicit stdout redirection")

    reap_order = run("/bin/sh -c 'sleep 0.05; exit 7' | /bin/sh -c 'exit 3'")
    require(reap_order.returncode == 3, "pipeline status depended on reap order")

    background = run('sleep 0.01 & echo foreground')
    require(background.returncode == 0 and background.stdout == "foreground\n", "background launch failed")

    with tempfile.TemporaryDirectory(prefix="splice-runtime-") as directory:
        root = pathlib.Path(directory)
        redirected = run('printf output >file; cat file', cwd=root)
        require(redirected.returncode == 0 and redirected.stdout == "output", "output redirection failed")

        ordered = run('printf out >file 2>&1; cat file', cwd=root)
        require(ordered.stdout == "out", "left-to-right descriptor plan failed")

        reversed_order = run('printf out 2>&1 >file; cat file', cwd=root)
        require(reversed_order.stdout == "out", "reversed descriptor plan did not execute")

        globbed = run('printf "<%s>\\n" *', cwd=root)
        require(globbed.returncode == 0 and "file" in globbed.stdout, "pathname expansion failed")

    directory = run('cd /tmp; pwd')
    require(directory.returncode == 0 and directory.stdout.rstrip() == os.path.realpath("/tmp"), "parent cd builtin failed")

    read_case = run('read value; printf "[%s]\\n" "$value"', input_data="line\n")
    require(read_case.returncode == 0 and read_case.stdout == "[line]\n", "read builtin failed")

    unquoted_names = run('greeting=hello; printf "[%s][%s]\n" $greeting $greeting_extra; '
                         'set -- a b c d e f g h i j k; printf "[%s][%s]\n" $10 ${10}')
    require(unquoted_names.stdout == "[hello][]\n[a0][j]\n",
            "unquoted $name did not take the whole variable name")

    quoted_space = run('x="a b"; printf "[%s]" "$x"; y=\'c d\'; printf "[%s]" "$y"; '
                       'printf "[%s]" a" "b; v="e f"; w=$v; printf "[%s]" "$w"; '
                       'export z="g h"; printf "[%s]\n" "$z"; IFS=,; echo a,b; printf "[%s]" $w')
    require(quoted_space.returncode == 0 and quoted_space.stdout == "[a b][c d][a b][e f][g h]\na,b\n[e f]",
            "quoted or escaped whitespace was split, or an assignment value was split")

    removal = run('x=abcabc; printf "[%s][%s][%s][%s]\n" "${x##a}" "${x%%c}" "${x#a}" "${x%c}"; '
                  'p=/usr/local/bin; printf "[%s]\n" "${p##*/}"')
    require(removal.stdout == "[bcabc][abcab][bcabc][abcab]\n[bin]\n",
            "longest prefix or suffix removal did not strip the pattern")

    with tempfile.TemporaryDirectory() as case_dir:
        (pathlib.Path(case_dir) / "notes.txt").write_text("")
        case_glob = run('case abc in *) echo star;; esac; case notes.txt in *.txt) echo txt;; esac; '
                        'p="n*"; case notes.txt in $p) echo var;; *) echo none;; esac',
                        cwd=pathlib.Path(case_dir))
    require(case_glob.stdout == "star\ntxt\nvar\n",
            "case patterns were pathname-expanded against the working directory")

    backtick = run('echo `echo hi`; x=`printf abc`; echo "[$x]"; echo "[`echo quoted`]"; '
                   'echo `echo \\`echo nested\\``; echo \\`literal\\`')
    require(backtick.returncode == 0 and backtick.stdout == "hi\n[abc]\n[quoted]\nnested\n`literal`\n",
            "backquoted command substitution was not executed")

    command_v = run('command -v printf; command -v no_such_splice_cmd; echo "rc=$?"; command -V printf; '
                    'f() { :; }; command -v f')
    require(command_v.stdout == "printf\nrc=1\nprintf is a shell builtin\nf\n" and command_v.stderr == "",
            "command -v/-V did not look up builtins and functions")

    exit_trap = run('trap "echo bye" EXIT; echo hi; exit 3; echo never')
    require(exit_trap.returncode == 3 and exit_trap.stdout == "hi\nbye\n",
            "EXIT trap did not run when the shell exited")
    subshell_trap = run("(trap 'echo sub' EXIT; echo in); echo \"$(trap 'echo cs' EXIT; echo inner)\"")
    require(subshell_trap.stdout == "in\nsub\ninner\ncs\n",
            "EXIT trap did not run when a subshell or command substitution finished")

    readonly_assign = run('readonly y=3 z=4; echo "$y $z"; readonly y=5; echo "y=$y"')
    require(readonly_assign.stdout == "3 4\n" and readonly_assign.returncode == 2 and
            "readonly variable" in readonly_assign.stderr,
            "readonly NAME=VALUE did not assign and protect the variable")
    readonly_write = run('readonly x=1; echo before; x=2; echo "x=$x"')
    require(readonly_write.stdout == "before\n" and readonly_write.returncode == 2 and
            "readonly variable" in readonly_write.stderr,
            "assigning to a readonly variable did not stop a non-interactive shell")
    readonly_subshell = run('readonly x=1; (x=2); echo "x=$x"; echo $(x=2; echo sub); echo after')
    require(readonly_subshell.stdout == "x=1\n\nafter\n" and readonly_subshell.returncode == 0,
            "a readonly assignment failure inside a subshell stopped the parent shell")
    readonly_or = run('readonly x=1; x=2 || echo or; echo after')
    require(readonly_or.stdout == "" and readonly_or.returncode == 2,
            "a readonly assignment failure on the left of || did not stop the shell")

    nested_quotes = run('printf "[%s]" "$(echo "a b")"; echo; echo "$(echo "$(echo deep)")"; '
                        'echo "`echo "bq"`"')
    require(nested_quotes.returncode == 0 and nested_quotes.stdout == "[a b]\ndeep\nbq\n",
            "double quotes inside a substitution inside double quotes ended the outer quote")

    quoted_at = run('set -- "a b" "" c; printf "<%s>" "$@"; echo; set --; set -- "$@"; echo "$#"; '
                    'set -- x y; printf "<%s>" p"$@"q; echo')
    require(quoted_at.stdout == "<a b><><c>\n0\n<px><yq>\n",
            "quoted dollar-at did not expand to one field per positional parameter")

    ifs_split = run('x=" a  b "; printf "[%s]" $x; echo; IFS=:; y="a::b:"; printf "[%s]" $y; echo; '
                        'IFS=" :"; z="a : : b:"; printf "[%s]" $z; echo; w="c "; printf "[%s]" $w""; echo')
    require(ifs_split.stdout == "[a][b]\n[a][][b]\n[a][][b]\n[c][]\n",
            "IFS field splitting produced empty or extra fields")

    # An unset IFS selects default whitespace; a set empty IFS disables
    # delimiter splitting but does not keep an implicit null argument.
    ifs_controls = [
        'unset IFS; x=" a  b "; set -- $x; printf "%s|%s|%s\\n" "$#" "$1" "$2"',
        'IFS=; x=" a  b "; set -- $x; printf "%s|%s\\n" "$#" "$1"',
        'unset IFS; x="a:b"; set -- $x; printf "%s|%s\\n" "$#" "$1"',
        'IFS=; x=; set -- $x; printf "%s\\n" "$#"; set -- "$x"; printf "%s\\n" "$#"',
    ]
    for script in ifs_controls:
        reference = subprocess.run(["/bin/sh", "-c", script], text=True, capture_output=True, check=False)
        observed = run(script)
        require((observed.returncode, observed.stdout, observed.stderr) ==
                (reference.returncode, reference.stdout, reference.stderr),
                f"IFS control differs from POSIX shell: {script}: {observed.stdout!r} versus {reference.stdout!r}")

    arithmetic_dollar = run('n=4; echo $(( $n + 1 )); set -- a b; echo $(( $# )); '
                            'false; echo $(( $? )); n=4; echo $(( ${n} + 1 )); echo $(( $(echo 6) + 1 ))')
    require(arithmetic_dollar.returncode == 0 and arithmetic_dollar.stdout == "5\n2\n1\n5\n7\n",
            "dollar expansions inside arithmetic expansion were not evaluated")

    nested_operand = run('y=deep; echo "${x:-${y}}" "${x:-$y}"; echo ${x:-${y}}; '
                         'echo "${x:-$(echo sub)}"; unset y; echo "${x:-${y:-fallback}}"')
    require(nested_operand.returncode == 0 and nested_operand.stdout == "deep deep\ndeep\nsub\nfallback\n",
            "operand of a parameter expansion was not expanded")

    pattern_question = run('x=abcdef; echo "${x#?bc}" "${x%de?}" "${x#a?}" "${x%?}" '
                           '"${x##?}" "${x%%?}" "${x#???}"; echo ${x#?}')
    require(pattern_question.stdout == "def abc cdef abcde bcdef abcde def\nbcdef\n",
            "question mark inside a removal pattern was treated as an operator")

    assignment_status = run('x=$(exit 3); echo $?; false; x=$(exit 4); echo $?; '
                            'x=$(exit 3) y=$(exit 5); echo $?; x=$(exit 6) > /dev/null; echo $?; '
                            'x=`exit 7`; echo $?; export y=$(exit 3); echo $?; x=1; echo $?')
    require(assignment_status.stdout == "3\n4\n5\n6\n7\n0\n0\n",
            "assignment-only command did not report its command substitution status")

    for_positional = run('set -- "a b" c; for i; do printf "[%s]\\n" "$i"; done; '
                         'set -- a b; for i; do printf "%s\\n" "$i"; done; '
                         'set -- a b; for i in; do echo no; done; echo end; '
                         'f() { for i; do printf "f%s\\n" "$i"; done; }; f p q')
    require(for_positional.stdout == "[a b]\n[c]\na\nb\nend\nfp\nfq\n",
            "for loop without an in clause did not iterate the positional parameters")

    positional_ops = run('set --; printf "[%s][%s][%s][%s]\\n" "${1-none}" "${1:-none}" "${1+set}" "${2-none}"; '
                         'set -- "" x; printf "[%s][%s][%s][%s]\\n" "${1-d}" "${1:-d}" "${1+yes}" "${1:+yes}"; '
                         'set -- abc; printf "[%s][%s][%s]\\n" "${1#a}" "${1%c}" "${1:+alt}"; '
                         'set -- 1 2 3 4 5 6 7 8 9 ten; printf "[%s][%s]\\n" "${10}" "${10#t}"')
    require(positional_ops.stdout == "[none][none][][none]\n[][d][yes][]\n[bc][ab][alt]\n[ten][en]\n",
            "operators on positional parameters were ignored")

    option_flags = run('echo "[$-][${-}]"; set -e; echo "[$-]"; set +e; set -u; echo "[$-]"; '
                       'set +u; set -C; echo "[$-]"; set +C; set -e; set +e; echo "[$-]"; '
                       'set -f; echo "[$-]"; set +f; echo "[$-]"')
    require(option_flags.returncode == 0 and option_flags.stderr == "" and
            option_flags.stdout == "[][]\n[e]\n[u]\n[C]\n[]\n[f]\n[]\n",
            "$- did not expand to the current shell option flags")
    printf_float = run('''printf "%f\\n" 1.5; printf "%5.2f|\\n" 3.14159; printf "%.0f %.3f\\n" 2.5 1; '''
                       '''printf "%e %E %g %G\\n" 12345.678 0.0000123 100000 0.5; '''
                       '''printf "%+f|% f|%-8.2f|\\n" 1.5 -1.5 3.14159; printf "%08.3f\\n" -2.5; '''
                       '''printf "%g\\n" 1.5 2.25''')
    require(printf_float.returncode == 0 and printf_float.stderr == "" and
            printf_float.stdout == ("1.500000\n 3.14|\n2 1.000\n1.234568e+04 1.230000E-05 100000 0.5\n"
                                    "+1.500000|-1.500000|3.14    |\n-002.500\n1.5\n2.25\n"),
            "printf floating-point conversions were rejected as unsupported")
    printf_bases = run('''printf "%d\\n" 0x10 0X1F +7 010 -0x10 -010 42 -3; '''
                       '''printf "%x %o %u\\n" 0x10 010 +7; printf "[%5d]\\n" 0x10; '''
                       '''printf "%d\\n" "'A"''')
    require(printf_bases.returncode == 0 and
            printf_bases.stdout == "16\n31\n7\n8\n-16\n-8\n42\n-3\n10 10 7\n[   16]\n65\n",
            "printf integer conversions ignored hexadecimal, octal, signed, or character operands")
    command_v_status = run('command -v echo nosuch_a; echo rc=$?; command -v nosuch_a echo; echo rc=$?; '
                           'command -v nosuch_a nosuch_b; echo rc=$?; command -v echo; echo rc=$?; '
                           'command -V echo nosuch_a > /dev/null; echo rc=$?')
    require(command_v_status.stdout == "echo\nrc=0\necho\nrc=0\nrc=1\necho\nrc=0\nrc=0\n",
            "command -v/-V with several operands did not report whether any operand was found")
    quoted_paren = run('echo $(echo "a)b"); echo "$(echo \'a)b\')"; '
                       'echo "$(echo a\\)b)"; x="$(echo "a)b")"; echo "$x"; '
                       'echo "prefix$(echo ")")suffix"; echo "$( (echo ")") )"')
    require(quoted_paren.returncode == 0 and
            quoted_paren.stdout == 'a)b\na)b\na)b\na)b\nprefix)suffix\n)\n',
            "a quoted or escaped ) inside a command substitution ended the substitution")

    with tempfile.TemporaryDirectory() as glob_dir:
        pathlib.Path(glob_dir, "aa.txt").touch()
        pathlib.Path(glob_dir, "ab.txt").touch()
        noglob = run('echo a*.txt; set -f; echo a*.txt; set +f; echo a*.txt; '
                    'set -o noglob; echo a*.txt; set +o noglob; echo a*.txt; '
                    'set -f; echo *; set -f; echo done', cwd=pathlib.Path(glob_dir))
    require(noglob.returncode == 0 and noglob.stderr == "" and
            noglob.stdout == "aa.txt ab.txt\na*.txt\naa.txt ab.txt\na*.txt\naa.txt ab.txt\n*\ndone\n",
            "set -f and set -o noglob did not disable pathname expansion")

    clustered = run('set -eu; echo "$-"; set +eu; echo "[$-]"; set -efC; echo "$-"')
    clustered_flags = clustered.stdout.splitlines()
    clustered_bad = run('set -ez; echo after')
    require(clustered.returncode == 0 and len(clustered_flags) == 3 and set(clustered_flags[0]) == {"e", "u"} and
            clustered_flags[1] == "[]" and set(clustered_flags[2]) == {"e", "f", "C"} and
            clustered_bad.stdout == "after\n" and "unsupported option" in clustered_bad.stderr,
            "clustered set options such as set -eu were not applied")
    clustered_exit = run('set -eu; false; echo after')
    require(clustered_exit.stdout == "" and clustered_exit.returncode != 0,
            "set -eu did not enable errexit")

    missing = run('definitely-not-a-splice-command')
    require(missing.returncode == 127 and "child launch failed" in missing.stderr, "exec failure status failed")

    unset_exit = run('set -u; echo before; echo ${undef}; echo after')
    require(unset_exit.stdout == "before\n" and unset_exit.returncode == 2,
            "an unset variable under set -u did not stop a non-interactive shell")
    unset_or = run('set -u; echo ${undef} || echo or; echo after')
    require(unset_or.stdout == "" and unset_or.returncode == 2,
            "an expansion error on the left of || did not stop the shell")
    unset_if = run('set -u; if echo ${undef}; then :; fi; echo after')
    require(unset_if.stdout == "" and unset_if.returncode == 2,
            "an expansion error in an if condition did not stop the shell")
    unset_child = run('set -u; (echo ${undef}); echo after; echo ${undef} | cat; echo done')
    require(unset_child.stdout == "after\ndone\n" and unset_child.returncode == 0,
            "an expansion error in a subshell or pipeline stopped the parent shell")

    readonly_unset = run('readonly x=1; echo before; unset x; echo after')
    require(readonly_unset.stdout == "before\n" and readonly_unset.returncode == 2 and
            "read only" in readonly_unset.stderr,
            "unsetting a readonly variable did not stop a non-interactive shell")
    readonly_unset_or = run('readonly x=1; unset -v x || echo or; echo after')
    require(readonly_unset_or.stdout == "" and readonly_unset_or.returncode == 2,
            "a readonly unset failure on the left of || did not stop the shell")
    readonly_unset_child = run('readonly x=1; (unset x); echo "sub=$?"; unset x | cat; echo "pipe=$?"; echo after')
    require(readonly_unset_child.stdout == "sub=2\npipe=0\nafter\n" and
            readonly_unset_child.returncode == 0,
            "a readonly unset failure inside a subshell or pipeline stopped the parent shell")
    local_readonly = run('f() { local x=1; readonly x; x=2; echo in:$x; }; f; echo after')
    require(local_readonly.stdout == "" and local_readonly.returncode == 2 and
            "readonly variable" in local_readonly.stderr,
            "assigning to a readonly local did not stop a non-interactive shell")
    local_readonly_scope = run('x=global; f() { local x=1; readonly x; }; f; echo "outer=$x"; x=2; echo "outer2=$x"')
    require(local_readonly_scope.stdout == "outer=global\nouter2=2\n" and local_readonly_scope.returncode == 0,
            "readonly on a local variable made the global variable readonly")
    local_readonly_reassign = run('f() { local x=1; readonly x; local x=2; echo in:$x; }; f; echo after')
    require(local_readonly_reassign.stdout == "" and local_readonly_reassign.returncode == 2,
            "local reassigned a readonly local variable")
    local_readonly_shadow = run('readonly x=1; f() { local x=2; echo in:$x; }; f; echo out:$x')
    require(local_readonly_shadow.stdout == "" and local_readonly_shadow.returncode == 2,
            "local hid a readonly global variable")
    local_readonly_unset = run('f() { local x=1; readonly x; unset x; echo in; }; f; echo after')
    require(local_readonly_unset.stdout == "" and local_readonly_unset.returncode == 2,
            "unsetting a readonly local variable did not stop a non-interactive shell")
    local_readonly_prefix = run('readonly x=1; f() { echo "in=$x"; }; x=2 f; echo after')
    require(local_readonly_prefix.stdout == "" and local_readonly_prefix.returncode == 2,
            "a function prefix assignment replaced a readonly variable")
    readonly_for = run('readonly x=1; echo before; for x in 2 3; do echo "loop:$x"; done; echo after:$x')
    require(readonly_for.stdout == "before\n" and readonly_for.returncode == 2 and
            "readonly variable" in readonly_for.stderr,
            "a for loop assigned to a readonly variable and kept running")
    readonly_for_child = run('readonly x=1; (for x in 2; do echo body; done); echo "sub=$? x=$x"; echo after')
    require(readonly_for_child.stdout == "sub=2 x=1\nafter\n" and readonly_for_child.returncode == 0,
            "a readonly for-loop assignment inside a subshell stopped the parent shell")

    readonly_unset_fn = run('readonly x=1; unset -f x; echo "fn=$? x=$x"')
    require(readonly_unset_fn.stdout == "fn=1 x=1\n" and readonly_unset_fn.returncode == 0,
            "unset -f on a readonly name changed the shell exit")
    plain_unset = run('y=2; unset y; echo "after=$? [$y]"')
    require(plain_unset.stdout == "after=0 []\n" and plain_unset.returncode == 0,
            "unsetting an ordinary variable failed")

    cond_glob = run('[[ abc == a* ]]; echo $?')
    require(cond_glob.stdout == "0\n",
            "[[ ]] pathname-expanded an unquoted pattern")
    cond_split = run("x='a b'; [[ $x == 'a b' ]]; echo $?")
    require(cond_split.stdout == "0\n",
            "[[ ]] field-split an unquoted expansion")
    quoted_case = run('case abc in "a*") echo yes;; *) echo no;; esac')
    require(quoted_case.stdout == "no\n",
            "a quoted case pattern treated * as a wildcard")
    escaped_case = run('case abc in a\\*) echo yes;; *) echo no;; esac')
    require(escaped_case.stdout == "no\n",
            "an escaped case pattern treated * as a wildcard")
    quoted_cond = run('[[ abc == "a*" ]]; echo $?')
    require(quoted_cond.stdout == "1\n",
            "a quoted [[ ]] pattern treated * as a wildcard")
    plain_case = run('case abc in a*) echo yes;; *) echo no;; esac')
    require(plain_case.stdout == "yes\n",
            "an unquoted case pattern stopped matching")

    braces = run('echo {a,b} {1..3} pre{x,y}post')
    require(braces.stdout == "a b 1 2 3 prexpost preypost\n",
            "brace expansion did not expand command words")
    quoted_braces = run("echo \"{a,b}\" '{a,b}'")
    require(quoted_braces.stdout == "{a,b} {a,b}\n",
            "quoted braces were expanded")
    brace_for = run('for i in {1..3}; do printf "%s" "$i"; done; echo')
    require(brace_for.stdout == "123\n",
            "brace expansion did not expand for-loop words")
    assigned_braces = run('x={a,b}; echo "$x"')
    require(assigned_braces.stdout == "{a,b}\n",
            "brace expansion changed an assignment")

    exported = run('export FOO=bar; /usr/bin/printenv FOO')
    require(exported.returncode == 0 and exported.stdout == "bar\n",
            "export did not place the variable in an external command environment")
    exported_later = run('FOO=bar; export FOO; /usr/bin/printenv FOO')
    require(exported_later.returncode == 0 and exported_later.stdout == "bar\n",
            "export of an existing variable did not reach an external command")
    unexported = run('FOO=bar; /usr/bin/printenv FOO; echo done')
    require(unexported.stdout == "done\n",
            "an unexported shell variable leaked into an external command")
    pipeline_export = run('export FOO=bar; /usr/bin/printenv FOO | cat')
    require(pipeline_export.stdout == "bar\n",
            "export did not reach an external command in a pipeline")

    return_outside = run('return 3; echo after')
    require(return_outside.stdout == "after\n" and "can only return from a function" in return_outside.stderr,
            "return outside a function stopped the script")
    return_inside = run('f() { return 4; }; f; echo $?')
    require(return_inside.stdout == "4\n",
            "return inside a function stopped working")

    local_outside = run('x=global; local x=local; echo $x')
    require(local_outside.stdout == "global\n"
            and "can only be used in a function" in local_outside.stderr,
            "local outside a function changed a global variable")
    local_inside = run('f() { local x=2; echo $x; }; x=1; f; echo $x')
    require(local_inside.stdout == "2\n1\n",
            "local inside a function did not stay local")

    missing_input = run('cat < missing-input-file')
    require(missing_input.returncode == 1 and "redirection failed" in missing_input.stderr
            and "child launch failed" not in missing_input.stderr,
            "a missing input redirection was reported as a child launch failure")
    missing_command = run('no-such-command-xyz')
    require(missing_command.returncode == 127 and "child launch failed" in missing_command.stderr,
            "a missing command lost its launch failure status")

    break_outside = run('break; echo after')
    require(break_outside.stdout == "after\n" and "only meaningful in a loop" in break_outside.stderr,
            "break outside a loop stopped the script")
    continue_outside = run('continue; echo after')
    require(continue_outside.stdout == "after\n" and "only meaningful in a loop" in continue_outside.stderr,
            "continue outside a loop stopped the script")
    break_inside = run('for i in 1 2 3; do echo $i; break; done; echo done')
    require(break_inside.stdout == "1\ndone\n",
            "break inside a loop stopped working")


    logical_symlink = run('cd /tmp && mkdir -p splice-logical-real splice-logical-holder && ln -sfn /tmp/splice-logical-real splice-logical-holder/link && cd /tmp/splice-logical-holder/link && pwd && cd .. && pwd')
    require(logical_symlink.stdout == "/tmp/splice-logical-holder/link\n/tmp/splice-logical-holder\n",
            "cd did not keep the logical path through a symlink")
    physical_symlink = run('cd -P /tmp/splice-logical-holder/link && pwd && cd .. && pwd')
    require(physical_symlink.stdout == "/tmp/splice-logical-real\n/tmp\n",
            "cd -P did not use the physical path")
    cd_dashdash = run('cd -- /tmp && pwd')
    require(cd_dashdash.stdout == "/tmp\n", "cd -- did not accept a directory operand")
    int64_min = run('echo $(( -9223372036854775808 ))')
    require(int64_min.returncode == 0 and int64_min.stdout == "-9223372036854775808\n",
            "arithmetic rejected the minimum signed 64-bit literal")
    empty_ifs_star = run('IFS=; set -- a b; echo "$*"')
    require(empty_ifs_star.stdout == "ab\n",
            "quoted $* joined with a space when IFS was empty")
    colon_ifs_star = run('IFS=:; set -- a b; echo "$*"')
    require(colon_ifs_star.stdout == "a:b\n",
            "quoted $* did not join with the first IFS character")
    unset_ifs_star = run('unset IFS; set -- a b; echo "$*"')
    require(unset_ifs_star.stdout == "a b\n",
            "quoted $* did not join with a space when IFS was unset")
    cd_dash = run('cd /tmp && cd - && pwd')
    require(cd_dash.returncode == 0 and cd_dash.stdout.splitlines()[-1] == str(pathlib.Path.cwd()),
            "cd - did not return to the previous directory")
    cd_dash_missing = run('unset OLDPWD; cd -; echo st:$?')
    require(cd_dash_missing.stdout == "st:1\n" and "OLDPWD not set" in cd_dash_missing.stderr,
            "cd - did not reject a missing OLDPWD")

    write_full = run('echo hi > /dev/full; echo status:$?')
    require(write_full.stdout == "status:1\n",
            "echo did not report a failed write to /dev/full")
    printf_full = run('printf hi > /dev/full; echo status:$?')
    require(printf_full.stdout == "status:1\n",
            "printf did not report a failed write to /dev/full")
    closed_stdout = run('echo hi >&-; echo status:$?')
    require(closed_stdout.stdout == "status:1\n",
            "echo did not report a write to a closed stdout")
    write_ok = run('echo hi; echo status:$?')
    require(write_ok.stdout == "hi\nstatus:0\n",
            "a successful echo write changed status")

    print("runtime cases: 88 passed")

    missing_type = run('type does-not-exist; echo st:$?')
    require(missing_type.stdout == "st:1\n" and "not found" in missing_type.stderr,
            "type reported a missing command as an external command")
    found_type = run('type ls')
    require(found_type.returncode == 0 and found_type.stdout.startswith("ls is /") ,
            "type did not report the path of an external command")
    umask_symbolic = run('umask 027; umask -S')
    require(umask_symbolic.returncode == 0 and umask_symbolic.stdout == "u=rwx,g=rx,o=\n",
            "umask -S did not print the symbolic mask")
    
    bang_test = run('[ ! -f /nope ]; echo st:$?')
    require(bang_test.returncode == 0 and bang_test.stdout == "st:0\n",
            "[ ! ... ] was rejected as a pipeline negation")
    bang_arg = run('echo !')
    require(bang_arg.returncode == 0 and bang_arg.stdout == "!\n",
            "! was rejected as a command argument")
    bang_pipeline = run('! false; echo st:$?')
    require(bang_pipeline.stdout == "st:0\n", "pipeline negation stopped working")

    case_pattern = run('x=abc; printf "%s %s\n" "${x^^a}" "${x^^b}"')
    require(case_pattern.returncode == 0 and case_pattern.stdout == "Abc aBc\n",
            "case conversion ignored the pattern")
    special_length = run('set -- ab cd; printf "%s %s %s\n" "${#1}" "${#@}" "${#?}"')
    require(special_length.returncode == 0 and special_length.stdout == "2 2 1\n",
            "length of a positional or special parameter was zero")
    bracket_pattern = run('x=abcabc; printf "%s %s %s\n" "${x%[bc]}" "${x#[a]}" "${x//[ab]/X}"; arr=(a b c); printf "%s\n" "${arr[1]}"')
    require(bracket_pattern.returncode == 0 and bracket_pattern.stdout == "abcab bcabc XXcXXc\nb\n",
            "a bracket pattern was parsed as an array subscript")
    printf_invalid_tail = run('printf "<%d>\n" 12abc; echo st:$?')
    require(printf_invalid_tail.stdout == "<12>\nst:1\n",
            "printf dropped the rest of the format after an invalid integer")
    printf_invalid_hex = run('printf "%x\n" 12abc')
    require(printf_invalid_hex.returncode == 1 and printf_invalid_hex.stdout == "c\n",
            "printf %x dropped output after an invalid integer")
    negative_length = run('x=abcdef; printf "%s\n" "${x:1:-1}" "${x:0:-1}" "${x:2}"')
    require(negative_length.returncode == 0 and negative_length.stdout == "bcde\nabcde\ncdef\n",
            "negative substring length was treated as the end of the value")
    stale_pwd = run('echo "$PWD"; dirs', cwd=pathlib.Path("/tmp"))
    require(stale_pwd.returncode == 0 and stale_pwd.stdout == "/tmp\n/tmp\n",
            "startup PWD did not follow the process working directory")

    printf_precision = run('printf "%.4d %#.4x %6x\n" 3 255 255')
    require(printf_precision.returncode == 0 and printf_precision.stdout == "0003 0x00ff     ff\n",
            "printf ignored integer precision or unsigned width")
    printf_star = run('printf "%*s|%.*s\n" 4 hi 2 abcdef')
    require(printf_star.returncode == 0 and printf_star.stdout == "  hi|ab\n",
            "printf rejected a star width or precision")

    with tempfile.TemporaryDirectory() as folder:
        root = pathlib.Path(folder)
        for command in ('printf "%s" fresh', '/bin/echo fresh'):
            target = root / "out"
            target.write_text("original")
            denied = run(f"set -o noclobber; {command} >out", cwd=root)
            require(denied.returncode != 0 and target.read_text() == "original",
                    "noclobber ordinary output overwrote an existing regular file")
            forced = run(f"set -o noclobber; {command} >|out", cwd=root)
            expected = "fresh" if command.startswith("printf") else "fresh\n"
            require(forced.returncode == 0 and target.read_text() == expected,
                    "explicit >| failed to override noclobber")
            appended = run('set -o noclobber; printf "%s" tail >>out', cwd=root)
            require(appended.returncode == 0 and target.read_text() == expected + "tail",
                    "noclobber interfered with append")
            copied = run('set -o noclobber; /bin/cat <out', cwd=root)
            require(copied.returncode == 0 and copied.stdout == expected + "tail",
                    "noclobber interfered with input")
            target.unlink()
            created = run(f"set -o noclobber; {command} >out", cwd=root)
            require(created.returncode == 0 and target.read_text() == expected,
                    "noclobber ordinary output failed to create a fresh file")

            # Existing nonregular files are not clobbered by writing to them.
            null = run(f"set -o noclobber; {command} >/dev/null", cwd=root)
            require(null.returncode == 0, "noclobber rejected an existing character device")
            link = root / "redirect-link"
            link.symlink_to(target)
            denied_link = run(f"set -o noclobber; {command} >redirect-link", cwd=root)
            require(denied_link.returncode != 0 and target.read_text() == expected,
                    "noclobber followed a link and modified a regular file")
            link.unlink()
            link.symlink_to("/dev/null")
            device_link = run(f"set -o noclobber; {command} >redirect-link", cwd=root)
            require(device_link.returncode == 0, "noclobber rejected a link to a nonregular file")
            link.unlink()

            fifo = root / "output-fifo"
            os.mkfifo(fifo)
            reader = subprocess.Popen(["/bin/cat", str(fifo)], stdout=subprocess.PIPE, text=True)
            try:
                writer = subprocess.run([str(EXECUTABLE), "-c", f"set -o noclobber; {command} >output-fifo"],
                                        cwd=root, text=True, capture_output=True, timeout=3, check=False)
                require(writer.returncode == 0, "noclobber rejected an existing FIFO")
                result, _ = reader.communicate(timeout=3)
                require(result == expected and reader.returncode == 0, "FIFO output was not preserved")
            finally:
                if reader.poll() is None:
                    reader.kill()
                    reader.communicate()
                fifo.unlink()

    type_all = run('type -a echo')
    require(type_all.returncode == 0 and type_all.stdout.startswith('echo is a shell builtin\n') and '/echo' in type_all.stdout,
            'type -a treated -a as a command name')
    export_p = run('EXPORT_P_PROBE=listed; export EXPORT_P_PROBE; export -p')
    require(export_p.returncode == 0 and "EXPORT_P_PROBE=listed" in export_p.stdout and export_p.stderr == "",
            "export -p rejected the listing option")

    set_o = run('set -o')
    require(set_o.returncode == 0 and 'errexit' in set_o.stdout and 'pipefail' in set_o.stdout,
            'set -o did not list shell options')
    echo_escape = run("echo -e 'a\\tb'; echo -ne hi")
    require(echo_escape.returncode == 0 and echo_escape.stdout == 'a\tb\nhi',
            'echo -e printed the option instead of interpreting escapes')

    type_kind = run('type -t echo; type -t ls')
    require(type_kind.returncode == 0 and type_kind.stdout == 'builtin\nfile\n',
            'type -t did not print the command kind')

    print("runtime cases passed")

    printf_plus = run('printf "%+d\n" 3')
    require(printf_plus.stdout == "+3\n", "printf %+d omitted the plus sign")
    printf_alt = run('printf "%#x\n" 255')
    require(printf_alt.stdout == "0xff\n", "printf %#x omitted the 0x prefix")
    printf_bad = run('printf "%d\n" abc; echo st:$?')
    require(printf_bad.stdout.endswith("st:1\n") and "expected numeric value" in printf_bad.stderr,
            "printf %d accepted a non-numeric operand")
    printf_empty = run('printf "%d\n" ""')
    require(printf_empty.returncode == 0 and printf_empty.stdout == "0\n",
            "printf %d rejected an empty operand")
    printf_b_stop = run('printf "%b\\n" "a\\\\cb\\\\nc"')
    require(printf_b_stop.returncode == 0 and printf_b_stop.stdout == "a",
            "printf %b did not stop at backslash-c")

    # The launcher may temporarily block SIGCHLD in the parent. An exec'ed
    # program must receive the original mask, including every pipeline stage.
    import shlex
    probe = shlex.quote("import signal; print(int(signal.SIGCHLD in signal.pthread_sigmask(signal.SIG_BLOCK, [])))")
    external = shlex.quote(sys.executable) + " -c " + probe
    plain = run(external)
    piped = run(external + " | /bin/cat")
    right = run("/bin/true | " + external)
    require(plain.returncode == 0 and plain.stdout == "0\n",
            "standalone spawn changed the original SIGCHLD mask")
    require(piped.returncode == 0 and piped.stdout == "0\n",
            "fast pipeline spawn inherited the launcher's blocked SIGCHLD")
    require(right.returncode == 0 and right.stdout == "0\n",
            "right pipeline stage inherited the launcher's blocked SIGCHLD")
    print("child signal mask preserved for standalone and both pipeline stages")

    # Braces are reserved in command/list positions, not lexical operators.
    with tempfile.TemporaryDirectory(prefix="splice-brace-oracle-") as folder:
        root = pathlib.Path(folder)
        reference = root / "reference"
        candidate = root / "candidate"
        reference.mkdir()
        candidate.mkdir()
        valid = [
            r'printf "<%s>\n" foo} { } foo{ }bar "}" \{',
            r'{ printf "<%s>\n" } {; }; printf done',
            r'f() { { printf "<%s>\n" foo} { }; }; }; f',
            r'for v in { }; do printf "<%s>\n" "$v"; done',
            r'printf data >}; cat <}; printf other >{; cat <{',
            r'{ printf "<%s>\n" {1}; }',
        ]
        for command in valid:
            expected = subprocess.run(["/bin/sh", "-c", command], text=True,
                                      capture_output=True, cwd=reference, timeout=3, check=False)
            actual = run(command, cwd=candidate)
            require(expected.returncode == 0 and
                    (actual.returncode, actual.stdout, actual.stderr) ==
                    (expected.returncode, expected.stdout, expected.stderr),
                    f"brace word oracle mismatch: {command!r}: actual {actual}, reference {expected}")
        for command in ("{ printf x }", "{ (printf x) }", "{ }", "}", "{ printf x; } }"):
            expected = subprocess.run(["/bin/sh", "-n", "-c", command], text=True,
                                      capture_output=True, timeout=3, check=False)
            actual = subprocess.run([str(EXECUTABLE), "-n", "-c", command], text=True,
                                    capture_output=True, timeout=3, check=False)
            require((actual.returncode == 0) == (expected.returncode == 0),
                    f"brace syntax oracle mismatch: {command!r}: actual {actual}, reference {expected}")
        print("brace word and group boundary: 6 process and 5 syntax oracle controls")

    # A bang is a reserved word at a command boundary, not a lexical separator.
    with tempfile.TemporaryDirectory(prefix="splice-bang-oracle-") as folder:
        root = pathlib.Path(folder)
        reference = root / "reference"
        candidate = root / "candidate"
        reference.mkdir()
        candidate.mkdir()
        valid = [
            r'printf "<%s>\n" foo! !bar "!" \! "$HOME"!',
            r'for v in ! x! !x; do printf "<%s>\n" "$v"; done',
            r'printf data >!; cat <!; printf "<%s>\n" later!',
            r'printf data >foo!; cat <foo!',
            r'! false | true; printf "%s\n" "$?"; ! true | false; printf "%s\n" "$?"',
            r'[ ! -f ./missing ]; printf "%s\n" "$?"',
        ]
        for command in valid:
            expected = subprocess.run(["/bin/sh", "-c", command], text=True,
                                      capture_output=True, cwd=reference, timeout=3, check=False)
            actual = run(command, cwd=candidate)
            require(expected.returncode == 0 and
                    (actual.returncode, actual.stdout, actual.stderr) ==
                    (expected.returncode, expected.stdout, expected.stderr),
                    f"bang word oracle mismatch: {command!r}: actual {actual}, reference {expected}")
        for command in ("!", "! ;", "! | true"):
            expected = subprocess.run(["/bin/sh", "-n", "-c", command], text=True,
                                      capture_output=True, timeout=3, check=False)
            actual = subprocess.run([str(EXECUTABLE), "-n", "-c", command], text=True,
                                    capture_output=True, timeout=3, check=False)
            require((actual.returncode == 0) == (expected.returncode == 0),
                    f"bang syntax oracle mismatch: {command!r}: actual {actual}, reference {expected}")
        extension = run('[[ ! -z x ]]; printf "%s\n" "$?"; [[ x != y ]]; printf "%s\n" "$?"')
        require(extension.stdout == "0\n0\n", "conditional negation or inequality changed")
        print("bang boundary: 6 process and 3 syntax oracle controls plus conditional extension")

    # Field splitting must retain per-character quote provenance into globbing.
    with tempfile.TemporaryDirectory(prefix="splice-quote-glob-") as folder:
        root = pathlib.Path(folder)
        for name in ("prefixA", "prefix*", "prefix*x", "prefixBx"):
            (root / name).touch()
        (root / "dir*").mkdir()
        (root / "dir*" / "one").touch()
        (root / "dirA").mkdir()
        (root / "dirA" / "two").touch()
        valid = [
            r'printf "<%s>\n" prefix"*"',
            r'printf "<%s>\n" prefix"*"*',
            r'printf "<%s>\n" "prefix"*',
            r'printf "<%s>\n" "dir*"/*',
            r'printf "<%s>\n" "missing*"*',
            r'x="prefixA prefix"; printf "<%s>\n" $x"*"',
            r'x="prefixA prefix"; printf "<%s>\n" $x*',
            r'IFS=; x=prefix; printf "<%s>\n" $x"*"',
            r'printf "<%s>\n" prefix\**',
        ]
        for command in valid:
            expected = subprocess.run(["/bin/sh", "-c", command], text=True,
                                      capture_output=True, cwd=root, timeout=3, check=False)
            observed = run(command, cwd=root)
            require((observed.returncode, observed.stdout, observed.stderr) ==
                    (expected.returncode, expected.stdout, expected.stderr),
                    f"quote/glob boundary differs from POSIX shell: {command!r}: "
                    f"actual {observed.stdout!r} expected {expected.stdout!r}")
        print("mixed quote and glob boundary: 9 process oracle controls")

    bracket_cases = [
        "case 7 in [[:digit:]]) echo yes;; *) echo no;; esac",
        "case x in [[:digit:]]) echo yes;; *) echo no;; esac",
        "case x in [![:digit:]]) echo yes;; *) echo no;; esac",
        "case Q in [[:alpha:][:digit:]]) echo yes;; *) echo no;; esac",
        "case 8 in [[:alpha:][:digit:]]) echo yes;; *) echo no;; esac",
        "case _ in [[:alpha:][:digit:]]) echo yes;; *) echo no;; esac",
        "case ']' in []]) echo yes;; *) echo no;; esac",
        "case ' ' in [[:blank:]]) echo yes;; *) echo no;; esac",
        "case '!' in [[:graph:]]) echo yes;; *) echo no;; esac",
        "case a in [[:digit:]a]) echo yes;; *) echo no;; esac",
    ]
    mismatches = []
    for command in bracket_cases:
        expected = subprocess.run(["/bin/sh", "-c", command], text=True,
                                  capture_output=True, timeout=3, check=False)
        actual = run(command)
        if (actual.returncode, actual.stdout, actual.stderr) != (
                expected.returncode, expected.stdout, expected.stderr):
            mismatches.append((command, actual.stdout, expected.stdout))
    # Conditional delimiters still work as standalone words; a bracket
    # atom inside a pattern must not become the conditional closing token.
    conditional = run('[[ 7 == [[:digit:]] ]]; printf "%s\\n" "$?"; [[ x == [[:digit:]] ]]; printf "%s\\n" "$?"')
    require(conditional.returncode == 0 and conditional.stdout == "0\n1\n",
            f"conditional markers and class atoms were not kept distinct: {conditional}")
    element_cases = [
        'arr=(abc def ghi); printf "%s\n" "${arr[0]:1}"',
        'arr=(abc def ghi); printf "%s\n" "${arr[0]:1:1}"',
        'arr=(abc def ghi); printf "%s\n" "${arr[1]#d}"',
        'arr=(abc def ghi); printf "%s\n" "${arr[1]/e/E}"',
        'arr=(abc def ghi); printf "%s\n" "${arr[1]%f}"',
        'arr=(abc DEF); printf "%s\n" "${arr[0]^^}"',
        'arr=(abc); printf "%s\n" "${arr[1]:-zz}"',
        'arr=(abc); printf "%s\n" "${arr[1]:=zz}"; printf "<%s>\n" "${arr[1]}"',
    ]
    element_mismatches = []
    for command in element_cases:
        expected = subprocess.run(["bash", "--noprofile", "--norc", "-c", command], text=True,
                                  capture_output=True, timeout=3, check=False)
        actual = run(command)
        if (actual.returncode, actual.stdout) != (expected.returncode, expected.stdout):
            element_mismatches.append((command, actual.stdout, expected.stdout))
    require(not element_mismatches, f"array element operators differ from bash: {element_mismatches}")

    array_cases = [
        'arr=(aa bb cc); printf "<%s>" "${arr[@]}"; echo',
        'arr=("a b" c); printf "<%s>" "${arr[@]}"; echo',
        'arr=(aa bb); printf "x<%s>" "${arr[@]}"; echo',
        'arr=(aa bb); printf "<%s>x" "${arr[@]}"; echo',
        'arr=(); printf "<%s>" "${arr[@]}"; echo end',
        'arr=(a "" b); printf "<%s>" "${arr[@]}"; echo',
        'arr=(aa bb); printf "<%s>" "${arr[*]}"; echo',
        'arr=("a b" c); x="${arr[@]}"; printf "<%s>\n" "$x"',
    ]
    array_mismatches = []
    for command in array_cases:
        expected = subprocess.run(["bash", "--noprofile", "--norc", "-c", command], text=True,
                                  capture_output=True, timeout=3, check=False)
        actual = run(command)
        if (actual.returncode, actual.stdout) != (expected.returncode, expected.stdout):
            array_mismatches.append((command, actual.stdout, expected.stdout))
    require(not array_mismatches, f"quoted array expansion differs from bash: {array_mismatches}")

    indexed_cases = [
        'arr[0]=a; printf "%s\n" "${arr[0]}"',
        'arr=(a b); arr[1]=z; printf "%s\n" "${arr[1]}"',
        'arr[1]="a b"; printf "<%s>\n" "${arr[1]}"',
        'i=2; arr[i]=q; printf "%s\n" "${arr[2]}"',
    ]
    indexed_mismatches = []
    for command in indexed_cases:
        expected = subprocess.run(["bash", "--noprofile", "--norc", "-c", command], text=True,
                                  capture_output=True, timeout=3, check=False)
        actual = run(command)
        if (actual.returncode, actual.stdout) != (expected.returncode, expected.stdout):
            indexed_mismatches.append((command, actual.stdout, expected.stdout))
    require(not indexed_mismatches, f"indexed array assignment differs from bash: {indexed_mismatches}")

    slice_cases = [
        'arr=(a b c d); printf "%s\n" "${arr[@]:1:2}"',
        'arr=(a b c d); printf "<%s>" "${arr[@]:1:2}"; echo',
        'arr=("a b" c d); printf "<%s>" "${arr[@]:0:2}"; echo',
        'arr=(a b c d); printf "<%s>" "${arr[@]: -2}"; echo',
        'arr=(a b c d); printf "<%s>" "${arr[*]:1:2}"; echo',
    ]
    slice_mismatches = []
    for command in slice_cases:
        expected = subprocess.run(["bash", "--noprofile", "--norc", "-c", command], text=True,
                                  capture_output=True, timeout=3, check=False)
        actual = run(command)
        if (actual.returncode, actual.stdout) != (expected.returncode, expected.stdout):
            slice_mismatches.append((command, actual.stdout, expected.stdout))
    require(not slice_mismatches, f"array slice differs from bash: {slice_mismatches}")

    print(f"POSIX bracket case mismatches: {len(mismatches)}/{len(bracket_cases)}")
    require(not mismatches, f"bracket atom parsing differs from shell oracle: {mismatches}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except AssertionError as error:
        print(f"runtime case failure: {error}", file=sys.stderr)
        raise SystemExit(1)
