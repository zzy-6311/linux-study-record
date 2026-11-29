#include <pthread.h>  // 引入 POSIX 线程声明，下面的线程、锁和条件变量来自这里。
#include <stdio.h>  // 引入标准输入输出声明，供 printf、fprintf、puts 和 stderr 使用。
#include <stdlib.h>  // 引入 exit 和 EXIT_FAILURE，用于报告失败后结束程序。
#include <string.h>  // 引入 strcmp 和 strerror，分别用于比较字符串和解释错误码。

#define CAPACITY 3  // 预处理宏：编译前用 3 替换 CAPACITY，三个有效下标是 0、1、2。

typedef struct {  // 开始定义结构体，并用 typedef 给整个类型取名（名字在右花括号后）。
    int slots[CAPACITY];  // 整数数组保存三个样本，入队和出队的位置分别由下面两个下标决定。
    int read_pos, write_pos, count;  // 三个 int 依次记录下一次从哪读、往哪写、还有几条有效数据。
    int finished;  // 结束标志：0 表示还可能产生数据，1 表示生产者已经收工。
    int total;  // 计划生产的条数，由 main 在线程启动前设置，运行中只读。
    pthread_mutex_t mutex;  // pthread_mutex_t 是类型，mutex 是成员名。两个线程用同一把锁保护队列状态。
    pthread_cond_t changed;  // pthread_cond_t 是类型，changed 是成员名。它供消费者等待通知；具体发生了什么要看 count 和 finished。
} Queue;  // 结束结构体定义，Queue 成为这个类型的名字，分号结束声明。

// pthread 函数返回 0 表示成功。实验遇到系统错误时打印原因并结束整个程序。
static void check(int err)  // static 限制函数名在本源文件内使用；void 表示无返回值；err 接收 pthread 调用的返回码。
{  // 进入 check 函数体。
    if (err != 0) {  // 只有返回码不等于 0 时才进入错误处理。
        fprintf(stderr, "pthread: %s\n", strerror(err));  // 向标准错误流 stderr 打印消息；strerror(err) 把错误码转成文字，%s 填入文字，反斜杠 n 换行。
        exit(EXIT_FAILURE);  // 用失败状态结束整个进程，包括其中的线程。
    }  // 结束错误分支。
}  // 结束 check；成功时直接回到调用处。

static void *consume(void *arg)  // 消费者线程入口：参数 arg 和返回值都是通用指针 void *，符合 pthread_create 要求的函数类型。
{  // 进入消费者函数体。
    Queue *q = arg;  // 把通用指针赋给 Queue 指针 q；q 指向 main 中同一份队列。后面的 q->成员 表示通过指针访问成员。
    for (;;) {  // for 的三个部分都留空，循环持续执行，遇到下面的 break 才跳出。
        check(pthread_mutex_lock(&q->mutex));  // & 取 mutex 成员的地址交给加锁函数；有人持锁就等待。外层 check 检查内层调用的返回码。
        while (q->count == 0 && q->finished == 0) {  // == 比较数值，&& 要求两项都成立：队列空且生产未结束才进入等待。每次醒来重新判断。
            // 进 wait 时持有锁；睡着时放开锁；返回时又持有锁。
            check(pthread_cond_wait(&q->changed, &q->mutex));  // 第一个地址指定等待哪个条件变量，第二个指定当前持有的锁。函数原子地释放锁并等待；成功返回前重新获得锁。
        }  // 结束等待循环；此时仍持锁，队列有数据或生产已经结束。

        // 已跳出 while。如果仍为空，只可能是 finished 已经置为 1。
        if (q->count == 0) {  // 持锁检查队列；此时若仍为空，结合上面的循环条件可知生产已经结束。
            check(pthread_mutex_unlock(&q->mutex));  // 退出前先归还锁，否则其他线程可能一直等下去。
            break;  // 跳出外层 for，转到 puts 输出退出消息。
        }  // 结束空队列退出分支；继续往下说明可以取一条。
        int value = q->slots[q->read_pos];  // 用读下标访问数组，把整数复制给本线程的局部变量 value。
        q->read_pos = (q->read_pos + 1) % CAPACITY;  // 下标先加一，再对容量取余，使读位置按 0、1、2、0 回绕。
        q->count -= 1;  // 减法赋值：取走一条，有效条数减一。
        check(pthread_mutex_unlock(&q->mutex));  // 读位置和条数都已更新，解锁让生产者可以入队。

        // 真实写文件也放这里。value 属于本线程，写得慢也不用一直占着队列锁。
        printf("处理样本 %d\n", value);  // %d 填入局部整数 value；锁外输出，队列里的原格子已经可以复用。
    }  // 本轮消费结束，回到 for 顶部再拿锁。
    puts("消费线程退出");  // 输出一行退出消息；puts 自动在末尾换行。
    return NULL;  // 结束当前消费者线程，以空指针作为线程返回值。
}  // 结束消费者函数定义。

static void *produce(void *arg)  // 生产者线程入口，arg 接收主线程传来的队列地址，返回类型为 void *。
{  // 进入生产者函数体。
    Queue *q = arg;  // 将 arg 解释为 Queue 指针，生产者与消费者看到同一个对象。
    for (int i = 1; i <= q->total; ++i) {  // i 从 1 开始，只要 i 小于等于 total 就执行，每轮 ++i 加一；total 为 0 时一次也不执行。
        int value = i * 10;  // 构造本轮的局部样本，前三次分别为 10、20、30。
        check(pthread_mutex_lock(&q->mutex));  // 取得队列的锁，再检查容量，保证检查和随后的写入属于同一段受保护操作。
        if (q->count < CAPACITY) {  // 有效条数小于容量才有空格；队满时跳过整个写入分支。
            q->slots[q->write_pos] = value;  // 把本轮的 value 写到 write_pos 指定的数组格子。
            q->write_pos = (q->write_pos + 1) % CAPACITY;  // 更新下次写入位置，取余让下标从最后一格绕回第一格。
            q->count += 1;  // 加法赋值：队列里的有效样本增加一条。
            check(pthread_cond_signal(&q->changed));  // 通知等待 changed 的消费者重新检查状态。此时生产者还持有锁，消费者须等锁可用才能继续。
        }  // 结束成功入队的分支。
        // 若队满则丢新。本实验最多生产三条；A6 再专门制造队满并统计。
        check(pthread_mutex_unlock(&q->mutex));  // 无论是否成功放入，都在这里解锁。
    }  // 本轮生产结束，执行 ++i，重新检查循环条件。

    check(pthread_mutex_lock(&q->mutex));  // 循环结束，再次加锁，准备发布“以后没有新样本”这个共享状态。
    q->finished = 1;  // 将 finished 改成 1；队列中已经存入的数据仍可继续取出。
    check(pthread_cond_signal(&q->changed));  // 发结束通知，特别是 empty 模式：消费者可能正睡在空队列上。
    check(pthread_mutex_unlock(&q->mutex));  // 放开锁，让被唤醒的消费者能重新拿锁读到 finished。
    return NULL;  // 结束当前生产者线程，返回空指针。
}  // 结束生产者函数定义。

int main(int argc, char **argv)  // 程序入口：argc 是参数个数（含程序名），argv 是参数字符串指针数组，argv[1] 是第一个额外参数。
{  // 进入主线程执行的 main 函数。
    // 未显式指定的整数成员初始化为 0。锁和条件变量分别用 pthread 的初始化器。
    Queue q = {.mutex = PTHREAD_MUTEX_INITIALIZER,  // 创建局部队列 q，用 .成员名 指定初始化值；此处初始化互斥锁。
            .changed = PTHREAD_COND_INITIALIZER, .total = 3};  // 初始化条件变量并设 total 为 3；省略的整数和数组元素自动置零。
    pthread_t producer, consumer;  // 声明两个 pthread_t 线程标识，用来保存创建结果，之后交给 join。
    const char *mode = argc > 1 ? argv[1] : "normal";  // 指向只读字符的指针 mode；三目运算符在有参数时选 argv[1]，否则选 normal。
    if (strcmp(mode, "empty") == 0)  // strcmp 返回 0 表示字符串相等；此处省略花括号，仅下一条语句受 if 控制。
        q.total = 0;  // empty 模式将计划条数设为 0，用点号访问结构体对象的成员。

    if (strcmp(mode, "backlog") == 0) {  // 参数为 backlog 时走积压实验分支。
        // 先等生产者完全结束，再启动消费者，保证队列里积压了三条。
        check(pthread_create(&producer, NULL, produce, &q));  // 创建生产者：&producer 接收线程标识，NULL 选择默认属性，produce 是入口函数，&q 是传给入口的参数。
        check(pthread_join(producer, NULL));  // 主线程等生产者退出；第二个参数 NULL 表示无需接收线程返回值。
        printf("消费者启动前：结束=%d，积压=%d\n", q.finished, q.count);  // 此时生产者已退出，消费者尚未启动；两个 %d 依次打印结束标志和积压条数。
        check(pthread_create(&consumer, NULL, consume, &q));  // 创建消费者并传入同一个 q 的地址，让它处理先前积压的数据。
    } else {  // 结束 backlog 分支；其他模式走下面的 else。
        // 先创建消费者；操作系统决定它与生产者实际先执行谁。
        check(pthread_create(&consumer, NULL, consume, &q));  // 先创建消费者，入口是 consume；创建顺序不能决定实际的调度顺序。
        check(pthread_create(&producer, NULL, produce, &q));  // 再创建生产者，两个工作线程现在可以并发处理同一队列。
        check(pthread_join(producer, NULL));  // 主线程等待生产者退出，此时消费者仍可继续运行。
    }  // 结束模式选择，两种路径都接着执行下面的消费者回收。
    check(pthread_join(consumer, NULL));  // 等待消费者退出并回收线程资源；返回后两个工作线程都已结束。
    // 两个 join 都完成，没人再访问 q，现在 main 可以查看结果并销毁同步对象。
    printf("最后剩余 %d 条\n", q.count);  // 打印最后有效条数；两个工作线程已被 join，此时读取 q.count 无并发写入。
    check(pthread_cond_destroy(&q.changed));  // 销毁条件变量，调用时已经没有线程会在它上面等待。
    check(pthread_mutex_destroy(&q.mutex));  // 销毁互斥锁，此时锁已释放，也没有其他线程会使用它。
    return 0;  // 向操作系统返回成功退出状态 0。
}  // 结束 main。
