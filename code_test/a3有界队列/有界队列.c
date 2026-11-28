#include <stdio.h>

#define CAPACITY 3  // 队列总共有几格；后面的独立实验只改这一行

typedef struct {
    int slots[CAPACITY]; // 真正存放样本的数组
    int read_pos;        // 当前最早的样本在哪一格
    int write_pos;       // 下次成功存入时用哪一格
    int count;           // 目前排队的样本数，范围是 0 到 CAPACITY
    int dropped;         // 从开始到现在，因队满而丢了几条新样本
} Queue;                 // 给这一整种结构起名 Queue

// 返回 1 表示存入成功，0 表示队满。q 是 main 里那个队列的地址。
static int push(Queue *q, int value)
{
    // q->count 读的是 q 指向的结构体里的 count。
    // 先判断再写数组，否则新来的 40 会覆盖还没取出的 10。
    if (q->count == CAPACITY) {
        q->dropped += 1;  // 只有确实因队满而拒绝样本时，才在这里计一次
        return 0;
    }

    q->slots[q->write_pos] = value;  // 把整数值复制进队列
    q->write_pos += 1;
    if (q->write_pos == CAPACITY)
        q->write_pos = 0;            // 容量 3 时，下标 2 用完就回到 0
    q->count += 1;
    return 1;
}

// 成功时返回 1，并通过 out 把最早的样本写给调用者；空队列返回 0。
static int pop(Queue *q, int *out)
{
    if (q->count == 0)
        return 0;                    // 没有数据，不能去读数组

    *out = q->slots[q->read_pos];    // out 指向 main 的 value，这句给 value 赋值
    q->read_pos += 1;
    if (q->read_pos == CAPACITY)
        q->read_pos = 0;
    q->count -= 1;                   // 这格已归还队列，下次可以覆盖
    return 1;
}

int main(void)
{
    Queue queue = {0};               // 刚开始没有样本，两个下标都从 0 开始
    int value;                       // 等 pop 成功后再看它的值

    push(&queue, 10);                // &queue 把队列地址交给函数，改动会保留下来
    push(&queue, 20);
    push(&queue, 30);
    if (push(&queue, 40) == 0)
        puts("40 没有入队");

    if (pop(&queue, &value) == 1)    // 函数返回成功，取出的样本在 value 里
        printf("取出 %d\n", value);

    push(&queue, 50);                // 复用刚刚腾出来的格子
    while (pop(&queue, &value) == 1)
        printf("取出 %d\n", value);  // 一次取一条，取空后结束循环

    printf("剩余 %d 条，因队满丢弃 %d 条\n", queue.count, queue.dropped);
    return 0;
}
