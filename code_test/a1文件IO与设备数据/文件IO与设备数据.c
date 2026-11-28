#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    // 默认读练习文件。运行时也可以传入板上温度文件的路径。
    // argc 包含程序名。比如 ./main demo.txt 的 argc 是 2，argv[1] 是 "demo.txt"。
    // 只运行 ./main 时，从程序的工作目录查找 temp.txt。
    const char *path = argc > 1 ? argv[1] : "a1文件IO与设备数据/temp.txt";
    // O_RDONLY 表示只读。成功时 fd 是文件描述符，后续 read 和 close 都用它。
    int fd = open(path, O_RDONLY);
    if (fd == -1) {
        // open 返回 -1 才会走这里。perror 会同时打印路径和系统给出的失败原因。
        perror(path);
        return 1;
    }

    char buf[32];
    // buf 有 32 格，只请求 31 字节，留一格写结束符。n 用有符号类型才能表示 -1。
    ssize_t n = read(fd, buf, sizeof buf - 1);
    // 读失败时 fd 已经打开，报告错误后仍要关闭它。
    if (n == -1) {
        perror("read");
        close(fd);
        return 1;
    }
    close(fd);

    // close 归还文件描述符；已经读进 buf 的字节还在，可以继续处理。
    printf("读到 %zd 个字节\n", n);
    if (n == 0) {
        puts("文件是空的，没有温度");
        return 1;
    }
    // 若读到 42000，n 为 5，字符在 buf[0] 到 buf[4]；在下一格标记字符串末尾。
    buf[n] = '\0';

    // end 帮我们检查整行。温度文件末尾可以有一个换行。
    char *end;
    // 先清除旧错误，以便判断这一次转换有没有超出 long 的范围。
    errno = 0;
    // 10 指十进制。传 &end 让 strtol 同时告诉我们它读到了哪里。
    long raw = strtol(buf, &end, 10);
    // end 仍在起点表示没读到数字；ERANGE 表示数值太大或太小。
    if (end == buf || errno == ERANGE) {
        puts("没有读到有效整数");
        return 1;
    }
    if (*end == '\n')
        ++end;
    // buf + n 指向刚补的结束符。跳过可选换行后应刚好走到这里。
    // 例如输入 42x 时，end 还指着 x，所以这条样本要报错。
    if (end != buf + n) {
        puts("数字后面还有多余字符");
        return 1;
    }

    // 除以 1000.0 保留小数，例如 42500 毫摄氏度会显示为 42.500 ℃。
    printf("原始读数 %ld，温度 %.3f ℃\n", raw, raw / 1000.0);
    return 0;
}
