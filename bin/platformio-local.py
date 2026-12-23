# trunk-ignore-all(ruff/F821)
# trunk-ignore-all(flake8/F821): For SConstruct imports
#
# Private build flags from platformio.local.ini (gitignored, fork), layered over every env's build_flags the way
# userPrefs.local.jsonc layers over userPrefs.jsonc. platformio.ini pulls the file in through extra_configs, where a
# missing file is skipped, so a stock checkout builds as before.
#
# An env's own build_flags key cannot be extended from another file - setting it there replaces the whole list - so
# the flags live in sections of their own, merged here before PlatformIO parses BUILD_FLAGS:
#
#   [local]                      every env
#   [local:<env>]                one env, applied after [local]
#
# In their build_flags:
#   -DNAME / -DNAME=VALUE        replaces every -DNAME already in the env's flags (a value change, not a redefinition)
#   -UNAME                       drops every -DNAME from the env's flags; a macro defined in a header is not affected
#   anything else                appended as is
#
# Other PlatformIO options (upload_port, monitor_port...) can be set in [env:<name>] sections of the same file: those
# keys are plain overrides. See platformio.local.ini.example.
import re
import shlex

Import("env")

DEFINE = re.compile(r"^-D\s*([A-Za-z_][A-Za-z0-9_]*)(=.*)?$")
UNDEFINE = re.compile(r"^-U\s*([A-Za-z_][A-Za-z0-9_]*)$")


def sectionFlags(config, section):
    if not config.has_section(section) or not config.has_option(section, "build_flags"):
        return []
    raw = config.get(section, "build_flags")
    lines = raw if isinstance(raw, list) else str(raw).splitlines()
    flags = []
    for line in lines:
        line = re.split(r"\s+;", line, maxsplit=1)[0].strip()
        if line and not line.startswith(";") and not line.startswith("#"):
            flags.extend(shlex.split(line, posix=False))
    return flags


def joinDefineTokens(tokens):
    """'-D', 'NAME=1' -> '-DNAME=1', so a define is one token whichever way it was written."""
    out = []
    i = 0
    while i < len(tokens):
        if tokens[i] in ("-D", "-U") and i + 1 < len(tokens):
            out.append(tokens[i] + tokens[i + 1])
            i += 2
        else:
            out.append(tokens[i])
            i += 1
    return out


def dropDefines(buildFlags, names):
    """Removes -DNAME[=...] for the given names, re-tokenizing only the build_flags lines that hold one."""
    result = []
    for item in buildFlags:
        if not any(name in item for name in names):
            result.append(item)
            continue
        kept = []
        for token in joinDefineTokens(shlex.split(item, posix=False)):
            m = DEFINE.match(token)
            if m and m.group(1) in names:
                continue
            kept.append(token)
        if kept:
            result.append(" ".join(kept))
    return result


config = env.GetProjectConfig()
pioEnv = env.get("PIOENV")
applied = []
for section in ("local", f"local:{pioEnv}"):
    flags = joinDefineTokens(sectionFlags(config, section))
    if not flags:
        continue
    buildFlags = list(env.get("BUILD_FLAGS", []))
    names = set()
    for flag in flags:
        m = DEFINE.match(flag) or UNDEFINE.match(flag)
        if m:
            names.add(m.group(1))
    buildFlags = dropDefines(buildFlags, names)
    buildFlags.extend(flag for flag in flags if not UNDEFINE.match(flag))
    env.Replace(BUILD_FLAGS=buildFlags)
    applied.append(f"[{section}] {len(flags)}")

if applied:
    print(f"platformio.local.ini build flags: {', '.join(applied)}")
