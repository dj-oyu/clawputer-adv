export class UartError extends Error {
  constructor(code, message) {
    super(message);
    this.code = code;
  }
}

// The firmware has tags but no request IDs. Only one command may be outstanding.
export function createEvalUart(socket, {
  bootTimeout = 8000, evalTimeout = 6000, recoveryTimeout = 4000,
} = {}) {
  let state = 'booting';
  let pending;
  let text = '';
  let queue = Promise.resolve();

  function complete(reply, error) {
    const waiter = pending;
    if (!waiter) return;
    pending = undefined;
    clearTimeout(waiter.timer);
    if (error) waiter.reject(error);
    else waiter.resolve(reply);
  }

  function disconnect() {
    state = 'disconnected';
    complete(undefined, new UartError('disconnected', 'QEMU UART disconnected'));
  }

  function exchange(tag, wait, command) {
    if (state === 'disconnected' || socket.destroyed) {
      return Promise.reject(new UartError('disconnected', 'QEMU UART disconnected'));
    }
    if (pending) throw new Error('A UART exchange is already pending');
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        complete(undefined, new UartError('timeout', `QEMU UART timed out waiting for ${tag}`));
      }, wait);
      pending = { tag, timer, resolve, reject };
      if (command) socket.write(`${command}\n`);
    });
  }

  socket.setEncoding('utf8');
  socket.on('data', (chunk) => {
    text += chunk;
    for (let nl = text.indexOf('\n'); nl >= 0; nl = text.indexOf('\n')) {
      const line = text.slice(0, nl);
      text = text.slice(nl + 1);
      if (!pending || !line.startsWith('CPJSON:')) continue;
      let reply;
      try {
        reply = JSON.parse(line.slice(7));
      } catch {
        continue;
      }
      if (reply?.tag === pending.tag) complete(reply);
    }
  });
  socket.on('error', disconnect);
  socket.on('close', disconnect);
  const boot = exchange('ready', bootTimeout).then((reply) => {
    if (state === 'disconnected') throw new UartError('disconnected', 'QEMU UART disconnected');
    state = 'ready';
    return reply;
  });

  function run(code) {
    const job = queue.then(async () => {
      if (state !== 'ready') throw new UartError('disconnected', 'QEMU UART is unavailable');
      try {
        return await exchange('EVAL_B64', evalTimeout, `EVAL_B64 ${Buffer.from(code).toString('base64')}`);
      } catch (error) {
        if (error.code === 'timeout') {
          state = 'recovering';
          try {
            // The firmware processes STATE after the timed-out EVAL. Discard its late
            // reply until STATE arrives, before giving the next request the UART.
            await exchange('state', recoveryTimeout, 'STATE');
            state = 'ready';
          } catch {
            disconnect();
            socket.destroy();
          }
        }
        throw error;
      }
    });
    queue = job.catch(() => {});
    return job;
  }

  return { boot, run, get ready() { return state === 'ready'; } };
}
