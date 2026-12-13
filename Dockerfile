FROM python:3.12-slim

RUN apt-get update && apt-get install -y --no-install-recommends \
    g++ \
    zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app

COPY krypton.hpp main.cpp test.cpp benchmark.py serve.py ./
COPY frontend ./frontend

RUN g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -pthread main.cpp -lz -o /app/krypton \
    && g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -pthread test.cpp -lz -o /tmp/krypton-test \
    && /tmp/krypton-test /tmp/krypton-test-db \
    && rm -rf /tmp/krypton-test /tmp/krypton-test-db

ENV PORT=8765
ENV HOST=0.0.0.0
ENV KRYPTON_DB=/tmp/krypton-data

EXPOSE 8765

CMD ["python3", "serve.py"]
