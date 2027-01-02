# 固件发布目录约定

当前检测开发版：[0.7.4-clock-origin](clock-origin-v0.7.4/README.md)，修复跨段累计tick与GPIO比较值的原点不一致；包含当前D0/D1/D2接口对齐实现，默认SHADOW。旧[0.7.3](gate-shadow-v0.7.3/README.md)保持原字节，审查项5仍明确暂缓。

每个版本使用独立目录。HEX直接放版本目录，多变体时放相应变体目录；BIN和ELF一起放该目录下的`artifacts/`。构建使用版本下被Git忽略的`.build/`，MAP、O、D、LST等不作为发布文件。

```text
release/<version>/
  README.md
  SHA256SUMS
  SOURCE_SHA256SUMS          可选：当时关键源码校验
  Shoot_Detect_CMZY26.hex
  artifacts/
    Shoot_Detect_CMZY26.bin
    Shoot_Detect_CMZY26.elf
  .build/                   Git忽略，保留MAP和中间文件供本地排查
```

多变体采用`<version>/normal/`、`<version>/<variant>/`，各自包含HEX和`artifacts/`；独立构建目录为`<version>/.build/<variant>/`。版本根说明与汇总校验保留。历史bypass镜像保留原字节，但当前固件已移除旁路宏，不再使用旧构建选项。

新版本示例（请使用尚未发布的目录名）：

```powershell
New-Item -ItemType Directory -Path 'release/<new-version>/.build' -Force | Out-Null
py -3 tools/check_adc_configuration.py
py -3 tools/selftest_drivers.py
make -s -j8 BUILD_DIR=release/<new-version>/.build
py -3 tools/check_driver_build.py release/<new-version>/.build/Shoot_Detect_CMZY26.elf
py -3 tools/package_release.py release/<new-version>/.build release/<new-version>
```

发布脚本只复制HEX、BIN、ELF并生成校验，不删除输入构建目录。若目标已经存在不同内容的镜像，会拒绝覆盖，要求使用新版本目录。发布前仍执行必要的宿主测试和内存检查；打包不替代验证。Ozone加载`artifacts/`内与烧录HEX同版的ELF。

`package_release.py` 发布成功后会调用 `tools/sync_jdebug_elf.py`，自动把根目录 `SD_dbg.jdebug` 的 `File.Open(...)` 对齐到本次发布 ELF。仅用make构建未打包时，也可运行 `py -3 tools/sync_jdebug_elf.py`（按修改时间选择最新有效ELF）、`--build-dir release/<version>/.build` 或 `--elf <path>` 立即更新；`--list`/`--dry-run` 可只查看不改文件。

`.gitignore`只允许release下HEX/BIN/ELF、Markdown说明及两种SHA256清单；`.build/`全部忽略。旧版本本次仅整理路径，镜像字节及其原始SHA256保持。旧构建命令作为当时记录，后续构建统一使用上述目录；不得覆盖已发布版本。原Git已跟踪的中间文件旧路径会显示删除，新位置均忽略，提交本次整理后不再跟踪。
