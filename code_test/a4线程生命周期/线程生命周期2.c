#include <stdio.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void)
{
    int value = 10;
    pid_t child = fork();  // 一次调用后有两条执行路径，从这里往下走
    if (child == -1) {
        perror("fork");
        return 1;
    }
    if (child == 0) {      // 在子进程中，fork 返回 0
        value = 20;
        printf("子进程 value = %d\n", value);
        fflush(stdout);   // _exit 不刷新标准输出，这里先把这行送出去
        _exit(0);
    }

    // 在父进程中，child 是子进程编号。最后的 0 表示按默认方式等待。
    if (waitpid(child, NULL, 0) == -1) {
        perror("waitpid");
        return 1;
    }
    printf("父进程 value = %d\n", value);
    return 0;
}
