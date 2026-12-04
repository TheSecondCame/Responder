// template_engine.h : 轻量 HTML 模板加载与单遍占位符渲染。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RES_TEMPLATE_ENGINE_H
#define RES_TEMPLATE_ENGINE_H

#include <filesystem>
#include <string>
#include <unordered_map>

// 显式指定模板目录（可选；未设置时自动探测 ./assets/templates 及可执行文件相邻/上级目录）
void set_template_dir(const std::filesystem::path& dir);

// 读取 assets/templates/<name> 并执行单遍 {{KEY}} 替换
std::string render_template(const std::string& name, const std::unordered_map<std::string, std::string>& vars = {});

#endif // RES_TEMPLATE_ENGINE_H
