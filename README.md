当前项目采用 文件覆盖式安装：把补丁包里的文件覆盖到白之章 0.35 的 NG2BWHITE 目录；不需要单独运行安装器，也不需要额外注入。

前提： 游戏原本已经能正常运行白之章 0.35，即 NINJAGAIDEN2BLACK\Binaries\Win64\Mods\bin\NG2BWHITE\ 目录已存在。

安装步骤：

完全退出游戏。
备份安装目录中原有的 main.dll 和 config.ini。
将白之章0.35_爆镖硬直补丁中的以下两个文件复制到
\NINJAGAIDEN2BLACK\Binaries\Win64\Mods\bin\NG2BWHITE\，覆盖原文件：
main.dll（96,768 字节，已包含白之章 0.35 和爆镖补丁）
config.ini
重新启动游戏即可。源码、说明.md 和 projectile_hitstun.patch 只是附带资料，不需要复制。
注意： 包里的 config.ini 是完整配置；如果用包里的 config.ini 覆盖现有文件，白之章其他设置也会恢复成包内默认值。若你改过其他设置，只复制 main.dll，或者手动合并 config.ini 中 [GAMEPLAY] 的爆镖相关项目。
