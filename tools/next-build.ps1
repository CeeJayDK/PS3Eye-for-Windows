# Raises the build number in src\version.h by one. A version is BIG.RELEASE.BUILD:
#   BIG      a major change; only CeeJay decides when
#   RELEASE  one more with every public release
#   BUILD    one more with every build, and never back to 0
# BIG and RELEASE are changed by hand, in all three lines.
$file = Join-Path $PSScriptRoot '..\src\version.h'
$text = [IO.File]::ReadAllText($file)
if ($text -notmatch 'STR "(\d+)\.(\d+)\.(\d+)"') { throw "No version found in $file" }
$big, $release, $build = $Matches[1..3]
$next = 1 + $build
$comma = "$big, $release, $build, 0"; $dots = """$big.$release.$build"""
if ($text.Split([string[]]$comma, 'None').Count -ne 2 -or $text.Split([string[]]$dots, 'None').Count -ne 3) { throw "The three lines in $file don't agree" }
[IO.File]::WriteAllText($file, $text.Replace($comma, "$big, $release, $next, 0").Replace($dots, """$big.$release.$next"""))
"PS3 Eye Camera $big.$release.$next"
