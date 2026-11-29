#define _POSIX_C_SOURCE 200809L  // 在系统头文件之前声明需要 POSIX 的线程、信号和时间接口。
#include <errno.h>               // errno 记录系统调用失败原因；EAGAIN 表示本次等信号超时。
#include <pthread.h>             // 互斥锁、条件变量、创建线程、等待线程结束。
#include <signal.h>              // SIGINT、信号集合以及 sigtimedwait。
#include <stdio.h>               // FILE、fopen、fprintf、fflush、fclose。
#include <stdlib.h>              // exit、EXIT_FAILURE。
#include <string.h>              // strerror 把错误码转换成人能读懂的文字。
#include <time.h>                // timespec 和 nanosleep，用来模拟慢写入。

#define CAPACITY 3               // 只留三个位置，让积压和丢样容易观察。

typedef struct {
    int slots[CAPACITY];         // 每个样本只存一个序号，方便用文件里的序号缺口观察丢样。
    int read_pos, write_pos;     // 下一次出队和入队分别使用哪个下标。
    int count, peak;             // 当前排队条数、运行至今最多同时排队的条数。
    int finished;                // 主线程置 1 表示生产结束，消费线程仍须处理队列里的余量。
    int io_error;                // 写线程把 I/O 错误码留给主线程；初始 0 表示正常。
    int enqueued, dropped, written; // 入队成功数、队满丢新数、成功写入并刷新到系统的条数。
    const char *path;            // 输出路径；在线程启动前赋值，运行中只读。
    pthread_mutex_t mutex;       // 两个线程操作队列和停止状态时使用同一把锁。
    pthread_cond_t changed;      // 让空队列上的消费者等待，收到数据或结束通知后重新检查。
} Queue;                         // Queue 是上面这个结构体的类型名。

static void check(int err)       // pthread 函数直接返回错误码，和文件 I/O 的 errno 用法不同。
{
    if (err != 0) {              // 线程接口本身失败时，这个教学程序直接报错退出。
        fprintf(stderr, "pthread: %s\n", strerror(err));
        exit(EXIT_FAILURE);
    }
}

static void report_io_error(Queue *q, int err) // 在错误发生处传入 errno，跨线程传递具体原因。
{
    check(pthread_mutex_lock(&q->mutex));     // 主线程也会读取 io_error，因此先取得队列锁。
    if (q->io_error == 0)                     // 留下第一个故障，便于找到最早的失败点。
        q->io_error = err;
    check(pthread_mutex_unlock(&q->mutex));   // 主线程下一次检查时就能看到错误码。
}

static void *writer(void *arg)                // 消费线程入口，arg 是 main 传来的 &q。
{
    Queue *q = arg;                           // 转成 Queue 指针后才能通过 -> 访问成员。
    FILE *out = fopen(q->path, "wx");          // 写入新文件；x 要求文件不存在，避免覆盖旧记录。
    if (out == NULL) {                        // 创建文件失败，例如父目录不存在或同名文件已存在。
        report_io_error(q, errno);            // 将错误交给主线程判断整个程序的退出状态。
        return NULL;                          // 本线程结束，主线程仍在运行。
    }
    for (;;) {                                // 每轮最多处理一个样本。
        check(pthread_mutex_lock(&q->mutex)); // 检查队列前拿锁。
        while (q->count == 0 && !q->finished) // 只有“空、且可能再来数据”才需要等。
            check(pthread_cond_wait(&q->changed, &q->mutex)); // 睡眠期间释放锁，返回时重新持锁。
        if (q->count == 0) {                  // 跳出 while 后仍为空，说明生产结束且已排空。
            check(pthread_mutex_unlock(&q->mutex));
            break;                            // 离开循环，去关闭文件。
        }
        int seq = q->slots[q->read_pos];      // 把样本复制到本线程局部变量，后面能在锁外使用。
        q->read_pos = (q->read_pos + 1) % CAPACITY; // 读指针越过最后一格就绕回第 0 格。
        q->count--;                           // 格子已可复用；此时这条样本还没写进文件。
        check(pthread_mutex_unlock(&q->mutex)); // 耗时操作前解锁，生产者可以继续采样。
        struct timespec delay = {.tv_nsec = 300000000L}; // 0 秒 + 3 亿纳秒，即 300 ms。
        while (nanosleep(&delay, &delay) == -1 && errno == EINTR) { /* 被打断就睡完剩余时间。 */ }
        if (fprintf(out, "%d\n", seq) < 0 || fflush(out) == EOF) { // 输出序号，及时检查缓冲写入错误。
            report_io_error(q, errno);        // 文件已不可可靠写入，向主线程报告。
            break;                            // 故障停止；尚未成功写入的样本留在统计差额中。
        }
        q->written++;                         // 只有写线程增加此项，主线程在 join 之后才读取。
    }
    if (fclose(out) == EOF)                   // 即使前面的写入成功，也检查关闭文件的结果。
        report_io_error(q, errno);
    return NULL;                              // 结束写线程。
}

int main(int argc, char **argv)
{
    Queue q = {.mutex = PTHREAD_MUTEX_INITIALIZER, .changed = PTHREAD_COND_INITIALIZER};
    // 上面初始化锁和条件变量；未列出的整数和数组元素自动置零。
    q.path = argc > 1 ? argv[1] : "a6慢写入与停止/a6-samples.txt"; // 第一个命令行参数可指定新的输出路径。
    sigset_t signals;                         // 保存要同步接收的一组信号。
    sigemptyset(&signals);                    // 从空集合开始。
    sigaddset(&signals, SIGINT);              // Ctrl+C 通常让终端向前台进程组发送 SIGINT。
    check(pthread_sigmask(SIG_BLOCK, &signals, NULL)); // 创建线程前屏蔽它，写线程也继承该屏蔽设置。
    pthread_t worker;                         // 保存写线程的标识，供结尾的 join 使用。
    check(pthread_create(&worker, NULL, writer, &q)); // 默认线程属性，执行 writer(&q)。
    int attempts = 0, wait_error = 0;         // 采样尝试次数和信号等待错误码，由主线程维护。
    struct timespec tick = {.tv_nsec = 100000000L}; // 每次最多等 100 ms；本例使用相对等待。
    for (;;) {
        int sig = sigtimedwait(&signals, NULL, &tick); // 取出待处理 SIGINT，或等到超时再采样。
        if (sig == SIGINT) break;             // 收到 Ctrl+C，转到循环后的排空步骤。
        if (sig == -1 && errno == EINTR) continue; // 其他信号打断等待就重试。
        if (sig == -1 && errno != EAGAIN) {   // EAGAIN 是正常的采样时机，其他错误需要报告。
            wait_error = errno;
            break;
        }
        check(pthread_mutex_lock(&q.mutex));  // main 里 q 是对象，因此用点号取成员。
        if (q.io_error != 0) {                // 写线程报告错误后停止采样，最多等到下一次检查。
            check(pthread_mutex_unlock(&q.mutex));
            break;
        }
        attempts++;                           // 每次尝试都分配新序号；被丢的序号会形成缺口。
            if (q.count < CAPACITY) {             // 有空位才接受这条新样本。
                q.slots[q.write_pos] = attempts;  // 将本次序号写进尾部格子。
                q.write_pos = (q.write_pos + 1) % CAPACITY; // 更新下一格的位置。
                q.count++;                        // 当前占用增加。
                q.enqueued++;                     // 历史入队总数也增加，出队时不会扣减此项。
                if (q.count > q.peak) q.peak = q.count; // 刷新队列峰值。
                check(pthread_cond_signal(&q.changed)); // 有新样本，通知等待中的写线程。
            } else {
                q.dropped++;                      // 队列已满，保留旧样本并计一次丢新。
        }
        check(pthread_mutex_unlock(&q.mutex)); // 允许消费者取走数据。
    }
    check(pthread_mutex_lock(&q.mutex));       // 将结束标志和通知放在同一次持锁操作中。
    q.finished = 1;                           // 从此不再产生新样本。
    check(pthread_cond_signal(&q.changed));   // 队列为空时也要叫醒消费者，让它检查 finished。
    check(pthread_mutex_unlock(&q.mutex));    // 先放锁，写线程才能继续排空。
    check(pthread_join(worker, NULL));        // 等写线程完成收尾，之后读取最终统计。
    printf("尝试=%d 入队=%d 丢新=%d 写入=%d 峰值=%d 未写成功=%d\n",
           attempts, q.enqueued, q.dropped, q.written, q.peak, q.enqueued - q.written);
    // 最后一项包含入队后尚未成功写出的样本；正常排空时应为 0。
    if (q.io_error) fprintf(stderr, "文件错误: %s\n", strerror(q.io_error)); // 显示写线程的错误。
    if (wait_error) fprintf(stderr, "等待错误: %s\n", strerror(wait_error)); // 显示主线程的错误。
    check(pthread_cond_destroy(&q.changed));  // join 后已没有等待者，可以销毁条件变量。
    check(pthread_mutex_destroy(&q.mutex));   // 两个线程都已放锁，销毁互斥锁。
    return (q.io_error || wait_error) ? EXIT_FAILURE : EXIT_SUCCESS; // 出错时让 shell 看到失败退出码。
}
