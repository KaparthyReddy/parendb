(create-table users (id int) (name text))
(create-table orders (id int) (user int) (total real))
(insert-all users '((1 "a") (2 "b") (3 "c")))
(insert-all orders '((1 1 9.5) (2 1 3.0) (3 3 7.25)))

(defproc order-total (uid)
  (reduce + 0.0
          (map (lambda (r) (nth r 2))
               (select orders :where (= user uid)))))

(defproc has-orders? (uid)
  (> (count orders :where (= user uid)) 0))

(print (select users :cols (name (order-total id))))
(print (select users :cols (name) :where (has-orders? id)))

(create-table acct (id int) (bal int))
(insert-all acct '((1 100) (2 50)))

(define (transfer from to amount)
  (transaction
   (lambda ()
     (update acct :set ((bal (- bal amount))) :where (= id from))
     (update acct :set ((bal (+ bal amount))) :where (= id to)))))

(transfer 1 2 30)
(print (select acct :cols (id bal)))
(print (procs))
