// functions.h : Responder 复用函数的定义。

// 版权声明：
// Copyright (C) 2023-2026 Science & Technology Association of Chengdu No.7 High School (STA). All Rights Reserved.

#ifndef RES_FUNCTIONS
#define RES_FUNCTIONS

#include <Windows.h>
#include <string>
#include <random>

std::wstring utf8_to_wide(const std::string& utf8);
bool path_exists_utf8(const std::string& path);
bool file_exists_utf8(const std::string& path);
bool dir_exists_utf8(const std::string& path);
bool create_dir_utf8(const std::string& path);
bool delete_file_utf8(const std::string& path);
bool move_file_replace_utf8(
	const std::string& src,
	const std::string& dst,
	DWORD flags = MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
bool RemoveDir(const char* szFileDir);
bool CopyDir(const char* szSrcDir, const char* szDstDir);
std::string get_ip_list();

class RandomGenerator {
public:
    static RandomGenerator& getInstance() {
        static RandomGenerator instance;
        return instance;
    }

    int getInt(int min, int max) {
        std::uniform_int_distribution<> dis(min, max);
        return dis(gen);
    }

    double getDouble(double min, double max) {
        std::uniform_real_distribution<> dis(min, max);
        return dis(gen);
    }

private:
    RandomGenerator() : gen(rd()) {}
    std::random_device rd;
    std::mt19937 gen;
};

#endif