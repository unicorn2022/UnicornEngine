# UnicornEngine 项目协作规范

## Git 工作流要求

- **自动提交与推送**：每次代码或文档编写/修改并完成编译与验证后，必须自动执行 `git add`、`git commit` 并 `git push` 到远程对应分支（默认 `origin main`），无需再次询问确认。
- **Commit 信息规范**：遵循 `<type>(<Scope>): <简明中文说明>`（如 `feat(Import): ...`、`fix(RDG): ...`、`docs(Design): ...`、`chore(Config): ...`）。
- **验证门禁**：涉及 C++ 或 Shader 改动时，提交前需完成编译并通过相关单元测试/冒烟验证；严禁将构建产物或临时缓存（`build/`、`build-vs/`、`ThirdParty/`、`cache/`）纳入提交。
