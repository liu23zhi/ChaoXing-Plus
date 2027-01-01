import { request } from '../utils/request';
export const AnswerWrapperHandlerConfig = {
    timeout_seconds: 60
};
export async function defaultAnswerWrapperHandler(answererWrappers, env) {
    const searchInfos = [];
    const temp = answererWrappers.map((wrapper) => ({
        ...JSON.parse(JSON.stringify(wrapper)),
        executeRequest: wrapper.executeRequest,
        prepareRequestData: wrapper.prepareRequestData,
        parseResponse: wrapper.parseResponse
    }));
    if (temp.length === 0) {
        throw new Error('题库配置不能为空，请配置后重新开始自动答题。');
    }
    await Promise.all(temp.map(async (wrapper) => {
        const { name = '未知题库', homepage = '#', method = 'get', type = 'fetch', contentType = 'json', headers = {}, data: wrapperData = {}, timeoutSeconds = AnswerWrapperHandlerConfig.timeout_seconds == null ? 60 : AnswerWrapperHandlerConfig.timeout_seconds, retry, executeRequest, handler = 'return (res)=> [JSON.stringify(res), undefined]' } = wrapper;
        try {
            let results = [];
            let requestData;
            let url;
            if (wrapper.prepareRequestData) {
                url = new URL(wrapper.url);
                requestData = wrapper.prepareRequestData(env);
            }
            else if (method.toLocaleLowerCase() === 'get') {
                url = new URL(resolvePlaceHolder(wrapper.url, { encodeURI: true }));
                Object.keys(wrapperData).forEach((key) => {
                    url.searchParams.set(key, resolvePlaceHolder(wrapperData[key]));
                });
                requestData = {};
            }
            else if (method.toLocaleLowerCase() === 'post') {
                url = new URL(wrapper.url);
                const data = Object.create({});
                Object.keys(wrapperData).forEach((key) => {
                    if (typeof wrapperData[key] === 'object' && Reflect.has(wrapperData[key], 'handler')) {
                        const dynamicHandler = Function(Reflect.get(wrapperData[key], 'handler'))();
                        if (typeof dynamicHandler !== 'function') {
                            throw new Error('data 字段解析器必须返回一个函数');
                        }
                        const result = dynamicHandler(env);
                        Reflect.set(data, key, result);
                    }
                    else {
                        Reflect.set(data, key, resolvePlaceHolder(wrapperData[key]));
                    }
                });
                requestData = data;
            }
            else {
                throw new Error('不支持的请求方式');
            }
            const timeoutMs = Math.max(1, timeoutSeconds) * 1000;
            const responseData = executeRequest
                ? await executeRequest({
                    url: url.toString(),
                    method: method.toLowerCase(),
                    contentType,
                    data: requestData,
                    headers: JSON.parse(JSON.stringify(headers || {})),
                    timeoutMs
                })
                : await request(url.toString(), {
                        method,
                        responseType: contentType,
                        data: requestData,
                        type,
                        headers: JSON.parse(JSON.stringify(headers || {})),
                        timeoutMs,
                        retry
                    });
            if (responseData === undefined) {
                throw new Error('题库请求超时，可能是题库问题，或者请检查网络或者重试。');
            }
            const responseHandler = wrapper.parseResponse ? wrapper.parseResponse : Function(handler)();
            if (typeof responseHandler !== 'function') {
                throw new Error('handler 响应处理器必须返回一个函数');
            }
            const info = responseHandler(responseData);
            if (info && Array.isArray(info)) {
                if (info.every((item) => Array.isArray(item))) {
                    results = results.concat(info.map((item) => ({
                        question: item[0],
                        answer: item[1],
                        extra_data: item[2] || {}
                    })));
                }
                else {
                    results.push({
                        question: info[0],
                        answer: info[1],
                        extra_data: info[2] || {}
                    });
                }
            }
            searchInfos.push({
                url: wrapper.url,
                name,
                homepage,
                results,
                response: responseData,
                data: requestData && requestData.questionEvidence && requestData.questionEvidence.version === 2
                    ? { ...requestData, questionEvidence: undefined } : requestData
            });
        }
        catch (error) {
            console.error(error);
            searchInfos.push({
                url: wrapper.url,
                name,
                homepage,
                results: [],
                response: undefined,
                data: undefined,
                error: (error && error.message) || '题库连接失败'
            });
        }
    }));
    function resolvePlaceHolder(data, options) {
        if (typeof data === 'string') {
            const matches = data.match(/\${(.*?)}/g) || [];
            matches.forEach((placeHolder) => {
                const value = env[placeHolder.replace(/\${(.*)}/, '$1')];
                data = data.replace(placeHolder, options && options.encodeURI ? encodeURIComponent(value) : value);
            });
        }
        else if (typeof data === 'object' && data !== null) {
            const keys = Object.keys(data);
            for (const key of keys) {
                data[key] = resolvePlaceHolder(data[key], options);
            }
        }
        return data;
    }
    return searchInfos;
}
