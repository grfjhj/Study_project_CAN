#ifndef ERROR_CODE_H
#define ERROR_CODE_H

typedef enum{
    PROJECT_OK=0,       //操作成功
    PROJECT_ERR_INVALID_ARG     = -1,   //参数无效
    PROJECT_ERR_TIMEOUT         = -2,   //等待超过约定时限
    PROJECT_ERR_BUSY            = -3,   //资源当前被占用，稍后可以重试
    PROJECT_ERR_UNAVAILABLE     = -4,    //当前配置或运行模式没有提供这项能力
    PROJECT_ERR_NO_DATA = -5   /* 当前没有可读样本，可以稍后重试 */
}ProjectError_t;



#endif /* ERROR_CODE_H */