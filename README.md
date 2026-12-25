# Retry storm proxy

A C++17 proxy that stops a short server slowdown from turning into an outage that never ends.

## Try it in your browser

**[Open the interactive simulator](https://apoorvajainrp21.github.io/retry-storm-proxy/)**

Slow the server, crash a proxy, and watch the requests move. It follows the same rules as the C++ code, and there is nothing to install. The source is in `index.html`.

## The problem

When a server slows down, clients time out and retry. The retries add more load, so the queue grows and more requests time out. Even after the server is healthy again, it stays busy answering requests that nobody is waiting for.

This happens in production. During [GitHub's outage on August 17, 2026](https://github.blog/news-insights/company-news/the-august-17-outage-and-the-work-ahead/), client retry loops added traffic while the service was recovering.

## Results

The server can finish about 100 requests per second and receives 80 new ones. It is slowed down for 10 seconds. Clients give up after 1 second.

| Setup | Time to recover once the server is healthy |
|---|---|
| No proxy, 3 retries | Never (90-second run) |
| No proxy, no retries | 40 seconds |
| **With the proxy, 3 retries** | **About 2 seconds** |

Three proxies sharing one limit, with 80 users per second:

| Failure | What happens |
|---|---|
| The shared counter crashes while traffic moves to another proxy | Served users drop to 40 per second, then rise to 64 after the fallback, and return to 80 when the counter is back |
| The busiest proxy crashes | Back to 80 users per second in about 4 seconds |

Measured on a Mac, one run per setup, with everything on the same machine. Exact numbers vary between runs.

## How it works

```
clients --> proxy A --\
        --> proxy B ----> server (10 workers)
        --> proxy C --/
              |
        shared counter
```

- **Limit requests in progress** (`limiter.h`). Extra requests are rejected at once, so the server only works on answers that can still arrive in time.
- **Adapt to the server** (`limiter.h`). A slow reply halves the limit. A fast reply raises it by 1 if every slot is in use. The proxy also checks the age of the oldest unanswered request, so it notices a frozen server that sends no replies.
- **Cap retries** (`retry_budget.h`). Each new request earns 0.1 of a token and each retry costs 1, so retries add at most 10% extra traffic.
- **Share one limit** (`limit_share.h`, `counter.cpp`). Each proxy reports its traffic every second and gets a matching part of the total limit.

## Design decisions

| Decision | Alternative | Why |
|---|---|---|
| Use response time as the signal | Successful replies per second | A quiet server and a slow server can both show 10 replies per second |
| Cut the limit in half, raise it by 1 | Change it equally both ways | Overload feeds itself, so react fast and test recovery carefully |
| Never let the limit reach 0 | Block everything | With no requests there are no replies, so the proxy could never see a recovery |
| If the counter is down, keep the last limits, then split equally after 3 seconds | Reject everything, or remove the limit | A short hiccup changes nothing, and equal shares are safe without any communication |
| Give every proxy 1 slot, then split the rest by traffic | Split everything, then apply a minimum of 1 | The second way can add up to more than the total |

## Run it

Needs a C++17 compiler on macOS or Linux.

```bash
bash run.sh          # the problem, without and with retries (about 3 minutes)
bash run_proxy.sh    # one proxy fixing it (about 1 minute)
bash run_cluster.sh  # three proxies surviving crashes (about 1 minute)
```

`run_proxy.sh` also accepts a duration, a slowdown and a retry budget. This runs a freeze with a 10% budget:

```bash
bash run_proxy.sh 35 10000 10
```

## Limitations

- It uses a small text protocol instead of HTTP.
- Clients retry at once. Backoff, jitter and `Retry-After` are not implemented.
- If a proxy is alive but cut off from the counter, the others stop counting it while it falls back to an equal share, so the total can go over the limit for a while.
- It has not been compared with an existing proxy such as Envoy, which has similar features.
