# 验收截图

`--shot` 生成的证据图，提交小 PNG（单张尽量 < 100 KB），issue 里引这里的路径。

```powershell
build\xie.exe --shot docs\shots\issue-6-sample-m2.png --file test\sample-m2.md
build\xie.exe --shot docs\shots\issue-7-preview-m3.png --file test\sample-m3.md --preview
build\xie.exe --shot docs\shots\issue-4-tree.png --vault test\vault-sample --file test\vault-sample\指南\快捷键.md
```

`--file` 渲染任意文档；不加时用启动示例。默认无选区，`--select <a>,<b>` 才加。
`--vault <目录>` 把左侧树渲染成该笔记根；`--file` 在根内时高亮对应行，在根外时反向链接面板
显示“不在笔记根内”。`--preview` 渲染预览而不是源码视图；两者都支持 `--scroll <dips>`。
