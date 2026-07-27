param(
  [string]$RepoPath = ".\references\ipodclickwheelgamespreservationproject"
)

Write-Host "Listing tracked files from HEAD (works even with invalid Windows filenames):"
git -C $RepoPath ls-tree -r --name-only HEAD

Write-Host "`nPreview README.md:"
git -C $RepoPath show HEAD:README.md
