// 在系统头文件前声明使用的 POSIX 接口版本，让编译器看到下面的时钟函数声明。
#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define PERIOD_MS 100  // 计划相邻两次采样间隔 100 ms；下面用名字引用这个数
#define WORK_MS 30
#define SAMPLES 8      // 每组运行 8 轮，循环下标从 0 到 7

// 读一次单调时钟。&t 让系统把秒和纳秒写回 t，调用方拿到这次读数。
static struct timespec now(void)
{
    struct timespec t;
    int rc = clock_gettime(CLOCK_MONOTONIC, &t);
    if (rc == -1) {
        perror("clock_gettime");
        exit(1);
    }
    return t;  // 把两个成员的值一起交回调用处
}

// 两个读数相减得到时长。秒差乘 1000，纳秒差除以一百万，单位都变成毫秒。
static double elapsed_ms(struct timespec from, struct timespec to)
{
    return (to.tv_sec - from.tv_sec) * 1000.0
           + (to.tv_nsec - from.tv_nsec) / 1000000.0;
}

// 时间点加上正的毫秒数；满一秒的纳秒要进位。
static struct timespec add_ms(struct timespec t, long ms)
{
    // t 按值传入，改的是副本；调用处原有的 start 不会跟着移动。
    t.tv_sec += ms / 1000;  // 整数除法取整秒，例如 1230 / 1000 得到 1
    t.tv_nsec += (ms % 1000) * 1000000L;  // % 取余数，剩下的 230 ms 转成纳秒；L 表示 long 常量
    // 例如原来是 3 秒 950 毫秒，再加 100 毫秒：进一秒，余下 50 毫秒。
    t.tv_sec += t.tv_nsec / 1000000000L;
    t.tv_nsec %= 1000000000L;  // 等价于 t.tv_nsec = t.tv_nsec % 1000000000L，只留下不足一秒的部分
    return t;  // 把两个成员的值一起交回调用处
}

// mode 为 0 时 request 是一段时长；TIMER_ABSTIME 下 request 是一个时钟读数。
static void sleep_on_clock(int mode, struct timespec request)
{
    // void 返回类型表示这次调用只负责等待；调用处不接收时间值。
    struct timespec remaining;  // 相对等待被信号打断时，系统在这里填写还剩多久
    int err;
    do {  // 先尝试等待一次，再由末尾的 while 决定是否重试
        // &request 指向要交给系统的时间。返回的 err 是状态码，0 表示等待完成。
        err = clock_nanosleep(CLOCK_MONOTONIC, mode, &request, &remaining);
        // 若相对等待被打断，只补睡剩余时长。绝对等待则继续用原先的目标时刻。
        if (err == EINTR && mode == 0)
            request = remaining;
    } while (err == EINTR);
    if (err != 0) {
        fprintf(stderr, "clock_nanosleep: %s\n", strerror(err));
        exit(1);
    }
}

static void experiment(int absolute)
{
    // 两个 0 分别初始化秒和纳秒。从零加 30 ms 可以构造“等待 30 ms”这个时长。
    struct timespec zero = {0, 0};
    struct timespec start = now();
    // start 整组保持不动。previous 每轮更新，用来计算相邻两次采样的间隔。
    struct timespec previous = start;

    // i 是本轮序号。采完一轮就加 1，到 8 时退出循环。
    for (int i = 0; i < SAMPLES; ++i) {
        struct timespec sample = now();  // 假设此刻开始读温度
        double actual = elapsed_ms(start, sample);
        double interval = elapsed_ms(previous, sample);
        // actual 从组起点算，interval 从上一行算。序号 0 没有上一行，暂填 0。
        const char *mode_name = "relative";
        if (absolute == 1)
            mode_name = "absolute";
        if (i == 0)
            interval = 0.0;

        int plan_ms = i * PERIOD_MS;  // 第 2 号样本计划在 2 × 100 ms 时采
        // 一行输出五列。%s 放文字，%d 放整数，%.2f 把毫秒数显示到小数点后两位。
        printf("%s,%d,%d,%.2f,%.2f\n", mode_name, i, plan_ms, actual, interval);
        previous = sample;
        // 最后一个样本已打印，可以直接结束；只有还有下一次采样时才需要等待。
        if (i + 1 == SAMPLES)
            break;

        struct timespec work_duration = add_ms(zero, WORK_MS);
        sleep_on_clock(0, work_duration);  // 模式 0：从现在开始等 30 ms，模拟处理数据
        // 例如第 0 次处理花了约 30 ms，两种模式在这里作出不同安排：
        // 绝对模式瞄准 start + 100 ms（还剩约 70 ms）；相对模式从现在再睡 100 ms。
        if (absolute == 1) {
            int next_ms = (i + 1) * PERIOD_MS;  // i 为 0 时，下个目标是起点后的 100 ms
            struct timespec deadline = add_ms(start, next_ms);
            sleep_on_clock(TIMER_ABSTIME, deadline);  // 到这个时刻就可以继续
        } else {
            struct timespec duration = add_ms(zero, PERIOD_MS);
            sleep_on_clock(0, duration);  // 从处理结束的这一刻起，再过 100 ms 才继续
        }
    }
}

int main(void)
{
    puts("mode,seq,plan_ms,actual_ms,interval_ms");
    experiment(0);  // 先测相对等待
    experiment(1);  // 从新的起点测绝对等待
    return 0;
}
