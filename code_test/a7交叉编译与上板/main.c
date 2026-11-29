#define _POSIX_C_SOURCE 200809L
#include <stdio.h>    // fopen、fscanf、printf
#include <time.h>     // clock_gettime、struct timespec
#include <unistd.h>   // sleep
#include "config.h"   // 本工程头文件，提供 SAMPLE_COUNT

int main(int argc, char **argv)
{
    // 程序名占 argv[0]；argv[1] 是你在命令行传入的温度文件路径。
    if (argc != 2) {
        fprintf(stderr, "用法: %s 温度文件路径\n", argv[0]);
        return 1;
    }
    puts("seq,monotonic_sec,temp_mC");  // CSV 表头：序号、单调时钟秒数、毫摄氏度
    for (int i = 0; i < SAMPLE_COUNT; ++i) {
        // 每轮重新打开，从文件开头读这个时刻的值。WSL 可传普通文件，板上可传 temp 节点。
        FILE *input = fopen(argv[1], "r");
        if (input == NULL) {
            perror(argv[1]);
            return 1;
        }
        long temperature;
        int fields = fscanf(input, "%ld", &temperature); // 尝试转换一个整数
        fclose(input);
        if (fields != 1) {  // 输入应是只含一个温度值的文件
            fprintf(stderr, "无法读取温度整数\n");
            return 1;
        }
        struct timespec t;
        if (clock_gettime(CLOCK_MONOTONIC, &t) == -1) {
            perror("clock_gettime");
            return 1;
        }
        printf("%d,%lld.%09ld,%ld\n", i + 1, (long long)t.tv_sec, t.tv_nsec, temperature);
        if (i + 1 < SAMPLE_COUNT)
            sleep(1);  // 为了便于看输出，每次读完约等一秒
    }
    fprintf(stderr, "完成 %d 次采样\n", SAMPLE_COUNT); // 写到标准错误，不混进 CSV
    return 0;
}
